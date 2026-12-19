#define _GNU_SOURCE
#include "vault.h"
#include "proto.h"
#include "wire.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

static int ensure_dir(const char *path, mode_t mode)
{
    struct stat st;
    if (mkdir(path, mode) == 0) return 0;
    if (errno == EEXIST && stat(path, &st) == 0 && S_ISDIR(st.st_mode)) return 0;
    return -errno;
}

static int ensure_parents_for_vault(const char *root, const char *plugin, char *vault_dir, size_t cap)
{
    char state_dir[256], plugin_dir[320];
    int rc;
    if (snprintf(state_dir, sizeof(state_dir), "%s/state", root) >= (int)sizeof(state_dir)) return -ENAMETOOLONG;
    if (snprintf(plugin_dir, sizeof(plugin_dir), "%s/state/%s", root, plugin) >= (int)sizeof(plugin_dir)) return -ENAMETOOLONG;
    if (snprintf(vault_dir, cap, "%s/vault", plugin_dir) >= (int)cap) return -ENAMETOOLONG;
    if ((rc = ensure_dir(root, 0755)) != 0) return rc;
    if ((rc = ensure_dir(state_dir, 0700)) != 0) return rc;
    if ((rc = ensure_dir(plugin_dir, 0700)) != 0) return rc;
    if ((rc = ensure_dir(vault_dir, 0700)) != 0) return rc;
    return 0;
}

int plugin_vault_key_valid(const char *key)
{
    size_t i, n;
    if (!key || !key[0]) return 0;
    n = strlen(key);
    if (n > 64) return 0;
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)key[i];
        int alnum = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
        if (i == 0 && !alnum) return 0;
        if (!alnum && c != '_' && c != '-' && c != '.') return 0;
        if (c == '.' && key[i + 1] == '.') return 0;
    }
    return 1;
}

int plugin_vault_dir(const char *root, const char *plugin, char *out, size_t cap)
{
    if (!root || !plugin || !out || cap == 0) return -EINVAL;
    if (snprintf(out, cap, "%s/state/%s/vault", root, plugin) >= (int)cap) return -ENAMETOOLONG;
    return 0;
}

int plugin_replaces_legacy_daemon(const char *plugin)
{
    return plugin && (strcmp(plugin, "com.melodious.webos") == 0 ||
                      strcmp(plugin, "com.melodious.androidtv") == 0);
}

static int check_flash_floor(const char *dir, size_t incoming, uint64_t floor)
{
    const char *env = getenv("MELODIOUS_TEST_FLASH_FREE");
    struct statvfs vfs;
    uint64_t avail;
    if (env && env[0]) {
        uint64_t mocked = strtoull(env, NULL, 10);
        if (mocked < floor + incoming) return -ENOSPC;
        return 0;
    }
    if (statvfs(dir, &vfs) != 0) return -errno;
    avail = (uint64_t)vfs.f_bavail * (uint64_t)(vfs.f_frsize ? vfs.f_frsize : vfs.f_bsize);
    if (avail < floor + (uint64_t)incoming) return -ENOSPC;
    return 0;
}

static int atomic_write_file(const char *dir, const char *path, const unsigned char *data, size_t len, mode_t mode)
{
    char tmp[420];
    int fd, dfd;
    size_t off = 0;
    if (snprintf(tmp, sizeof(tmp), "%s.tmp.%ld", path, (long)getpid()) >= (int)sizeof(tmp)) return -ENAMETOOLONG;
    fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, mode);
    if (fd < 0) return -errno;
    while (off < len) {
        ssize_t n = write(fd, data + off, len - off);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            int err = n < 0 ? -errno : -EIO;
            close(fd);
            unlink(tmp);
            return err;
        }
        off += (size_t)n;
    }
    if (fchmod(fd, mode) != 0 || fsync(fd) != 0) {
        int err = -errno;
        close(fd);
        unlink(tmp);
        return err;
    }
    close(fd);
    if (rename(tmp, path) != 0) {
        int err = -errno;
        unlink(tmp);
        return err;
    }
    dfd = open(dir, O_RDONLY | O_CLOEXEC);
    if (dfd >= 0) {
        (void)fsync(dfd);
        close(dfd);
    }
    return 0;
}

int plugin_vault_get(const char *root, const char *plugin, const char *key,
                     unsigned char *out_buf, size_t cap, size_t *out_len)
{
    char vdir[360], path[440];
    struct stat st;
    int fd;
    size_t got = 0;
    if (!root || !plugin || !plugin_vault_key_valid(key) || !out_buf || !out_len) return -EINVAL;
    if (plugin_vault_dir(root, plugin, vdir, sizeof(vdir)) != 0) return -ENAMETOOLONG;
    if (snprintf(path, sizeof(path), "%s/%s", vdir, key) >= (int)sizeof(path)) return -ENAMETOOLONG;
    fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return -errno;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        close(fd);
        return -EINVAL;
    }
    if ((size_t)st.st_size > cap || (size_t)st.st_size > PLUGIN_VAULT_RECORD_MAX) {
        close(fd);
        return -EFBIG;
    }
    while (got < (size_t)st.st_size) {
        ssize_t n = read(fd, out_buf + got, (size_t)st.st_size - got);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            close(fd);
            return n < 0 ? -errno : -EIO;
        }
        got += (size_t)n;
    }
    close(fd);
    *out_len = got;
    return 0;
}

static size_t vault_usage_excluding(const char *vdir, const char *exclude_key)
{
    DIR *d = opendir(vdir);
    struct dirent *de;
    size_t total = 0;
    if (!d) return 0;
    while ((de = readdir(d)) != NULL) {
        char path[440];
        struct stat st;
        if (de->d_name[0] == '.') continue;
        if (exclude_key && strcmp(de->d_name, exclude_key) == 0) continue;
        if (!plugin_vault_key_valid(de->d_name)) continue;
        if (snprintf(path, sizeof(path), "%s/%s", vdir, de->d_name) >= (int)sizeof(path)) continue;
        if (lstat(path, &st) == 0 && S_ISREG(st.st_mode)) total += (size_t)st.st_size;
    }
    closedir(d);
    return total;
}

static int vault_set_with_floor(const char *root, const char *plugin, const char *key,
                                const unsigned char *data, size_t len, uint64_t floor)
{
    char vdir[360], path[440];
    int rc;
    size_t used;
    if (!root || !plugin || !plugin_vault_key_valid(key) || (!data && len > 0)) return -EINVAL;
    if (len > PLUGIN_VAULT_RECORD_MAX) return -EFBIG;
    if ((rc = ensure_parents_for_vault(root, plugin, vdir, sizeof(vdir))) != 0) return rc;
    used = vault_usage_excluding(vdir, key);
    if (used + len > PLUGIN_VAULT_QUOTA_MAX) return -EFBIG;
    if ((rc = check_flash_floor(vdir, len, floor)) != 0) return rc;
    if (snprintf(path, sizeof(path), "%s/%s", vdir, key) >= (int)sizeof(path)) return -ENAMETOOLONG;
    return atomic_write_file(vdir, path, data ? data : (const unsigned char *)"", len, 0600);
}

int plugin_vault_set(const char *root, const char *plugin, const char *key,
                     const unsigned char *data, size_t len)
{
    return vault_set_with_floor(root, plugin, key, data, len, PLUGIN_FLASH_FLOOR);
}

int plugin_vault_delete(const char *root, const char *plugin, const char *key)
{
    char vdir[360], path[440];
    if (!root || !plugin || !plugin_vault_key_valid(key)) return -EINVAL;
    if (plugin_vault_dir(root, plugin, vdir, sizeof(vdir)) != 0) return -ENAMETOOLONG;
    if (snprintf(path, sizeof(path), "%s/%s", vdir, key) >= (int)sizeof(path)) return -ENAMETOOLONG;
    if (unlink(path) != 0) return -errno;
    return 0;
}

int plugin_vault_list(const char *root, const char *plugin, const char *prefix,
                      char *json_out, size_t cap)
{
    char vdir[360];
    DIR *d;
    struct dirent *de;
    size_t pos = 0, plen = prefix ? strlen(prefix) : 0;
    int first = 1;
    if (!root || !plugin || !json_out || cap < 3) return -EINVAL;
    if (plugin_vault_dir(root, plugin, vdir, sizeof(vdir)) != 0) return -ENAMETOOLONG;
    if (plugin_buf_printf(json_out, cap, &pos, "[") != 0) return -EFBIG;
    d = opendir(vdir);
    if (d) {
        while ((de = readdir(d)) != NULL) {
            if (de->d_name[0] == '.' || !plugin_vault_key_valid(de->d_name)) continue;
            if (strstr(de->d_name, ".tmp.") != NULL) continue;
            if (plen > 0 && strncmp(de->d_name, prefix, plen) != 0) continue;
            if (!first && plugin_buf_printf(json_out, cap, &pos, ",") != 0) {
                closedir(d);
                return -EFBIG;
            }
            if (plugin_json_append_str(json_out, cap, &pos, de->d_name) != 0) {
                closedir(d);
                return -EFBIG;
            }
            first = 0;
        }
        closedir(d);
    }
    if (plugin_buf_printf(json_out, cap, &pos, "]") != 0) return -EFBIG;
    return 0;
}

static int marker_path(const char *root, const char *plugin, char *out, size_t cap)
{
    if (snprintf(out, cap, "%s/state/%s/migrated.v1", root, plugin) >= (int)cap) return -ENAMETOOLONG;
    return 0;
}

int plugin_migration_committed(const char *root, const char *plugin)
{
    char path[360];
    struct stat st;
    if (!root || !plugin || marker_path(root, plugin, path, sizeof(path)) != 0) return 0;
    return lstat(path, &st) == 0 && S_ISREG(st.st_mode);
}

int plugin_migration_commit(const char *root, const char *plugin)
{
    char vdir[360], pdir[320], path[360];
    int rc;
    if (!root || !plugin) return -EINVAL;
    if ((rc = ensure_parents_for_vault(root, plugin, vdir, sizeof(vdir))) != 0) return rc;
    if (snprintf(pdir, sizeof(pdir), "%s/state/%s", root, plugin) >= (int)sizeof(pdir)) return -ENAMETOOLONG;
    if (marker_path(root, plugin, path, sizeof(path)) != 0) return -ENAMETOOLONG;
    return atomic_write_file(pdir, path, (const unsigned char *)"1\n", 2, 0600);
}

void plugin_migration_abort(const char *root, const char *plugin)
{
    char vdir[360];
    DIR *d;
    struct dirent *de;
    if (!root || !plugin || plugin_migration_committed(root, plugin)) return;
    if (plugin_vault_dir(root, plugin, vdir, sizeof(vdir)) != 0) return;
    d = opendir(vdir);
    if (!d) return;
    while ((de = readdir(d)) != NULL) {
        char path[440];
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
        if (snprintf(path, sizeof(path), "%s/%s", vdir, de->d_name) < (int)sizeof(path)) unlink(path);
    }
    closedir(d);
    rmdir(vdir);
}

static int copy_legacy_file_to_vault(const char *root, const char *plugin,
                                     const char *src_path, const char *key, uint64_t floor)
{
    unsigned char *buf;
    struct stat st;
    int fd, rc;
    size_t got = 0;
    fd = open(src_path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return errno == ENOENT ? 0 : -errno;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        close(fd);
        return -EINVAL;
    }
    if ((size_t)st.st_size > PLUGIN_VAULT_RECORD_MAX) {
        close(fd);
        return -EFBIG;
    }
    buf = malloc((size_t)st.st_size + 1);
    if (!buf) {
        close(fd);
        return -ENOMEM;
    }
    while (got < (size_t)st.st_size) {
        ssize_t n = read(fd, buf + got, (size_t)st.st_size - got);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            free(buf);
            close(fd);
            return -EIO;
        }
        got += (size_t)n;
    }
    close(fd);
    rc = vault_set_with_floor(root, plugin, key, buf, got, floor);
    free(buf);
    return rc;
}

static int is_androidtv_legacy_file(const char *name)
{
    size_t n;
    if (!plugin_vault_key_valid(name)) return 0;
    if (strcmp(name, "client.key.der") == 0 || strcmp(name, "client.crt.der") == 0 ||
        strcmp(name, "tvs.tsv") == 0) return 1;
    n = strlen(name);
    if (strncmp(name, "tv-", 3) == 0 && n > 11 && strcmp(name + n - 8, ".crt.der") == 0) return 1;
    if (strncmp(name, "inputs-", 7) == 0 && n > 11 && strcmp(name + n - 4, ".tsv") == 0) return 1;
    return 0;
}

int plugin_migrate_legacy(const char *root, const char *plugin, const char *legacy_root, int converting)
{
    char src_dir[320], src_file[440];
    const char *base;
    uint64_t floor = converting && plugin_replaces_legacy_daemon(plugin)
        ? PLUGIN_VAULT_SWAP_MARGIN : PLUGIN_FLASH_FLOOR;
    if (!root || !plugin) return -EINVAL;
    if (plugin_migration_committed(root, plugin)) return 0;
    base = (legacy_root && legacy_root[0]) ? legacy_root : "/data/codex";
    if (strcmp(plugin, "com.melodious.webos") == 0) {
        if (snprintf(src_file, sizeof(src_file), "%s/webos/tvs.tsv", base) >= (int)sizeof(src_file)) return -ENAMETOOLONG;
        return copy_legacy_file_to_vault(root, plugin, src_file, "tvs.tsv", floor);
    }
    if (strcmp(plugin, "com.melodious.androidtv") == 0) {
        DIR *d;
        struct dirent *de;
        if (snprintf(src_dir, sizeof(src_dir), "%s/androidtv", base) >= (int)sizeof(src_dir)) return -ENAMETOOLONG;
        d = opendir(src_dir);
        if (!d) return errno == ENOENT ? 0 : -errno;
        while ((de = readdir(d)) != NULL) {
            int rc;
            if (!is_androidtv_legacy_file(de->d_name)) continue;
            if (snprintf(src_file, sizeof(src_file), "%s/%s", src_dir, de->d_name) >= (int)sizeof(src_file)) continue;
            rc = copy_legacy_file_to_vault(root, plugin, src_file, de->d_name, floor);
            if (rc != 0) {
                closedir(d);
                return rc;
            }
        }
        closedir(d);
        return 0;
    }
    return 0;
}
