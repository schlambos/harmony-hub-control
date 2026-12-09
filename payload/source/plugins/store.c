#define _GNU_SOURCE
#include "store.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

int plugin_runtime_dir(const char *path)
{
    struct stat st;
    return lstat(path, &st) == 0 && S_ISDIR(st.st_mode) &&
        st.st_uid == 0 && !(st.st_mode & 022);
}

int plugin_read_record(const char *root, unsigned index, char *id,
                       unsigned *generation, unsigned *previous)
{
    char path[256], line[80], end;
    id[0] = '\0';
    *generation = 0;
    *previous = 0;
    if (snprintf(path, sizeof(path), "%s/registry", root) >= (int)sizeof(path) ||
        !plugin_runtime_dir(root) || !plugin_runtime_dir(path) ||
        snprintf(path, sizeof(path), "%s/registry/%u", root, index) >= (int)sizeof(path)) return 0;
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return 0;
    struct stat st;
    ssize_t n = -1;
    if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == 0 && !(st.st_mode & 022))
        n = read(fd, line, sizeof(line) - 1);
    close(fd);
    if (n > 0 && n < (ssize_t)sizeof(line) - 1 && !memchr(line, '\0', (size_t)n)) {
        line[n] = '\0';
        int fields = sscanf(line, "%48s %u %u %c", id, generation, previous, &end);
        if ((fields == 2 || fields == 3) && plugin_id_valid(id, 1) &&
            *generation >= 1 && *generation <= 3 && *previous <= 3 && *previous != *generation)
            return 1;
    }
    id[0] = '\0';
    *generation = 0;
    *previous = 0;
    return 0;
}

static int private_directory(const char *path, int create)
{
    struct stat st;
    if (create && mkdir(path, 0700) < 0 && errno != EEXIST) return 0;
    return lstat(path, &st) == 0 && S_ISDIR(st.st_mode) && st.st_uid == 0 &&
        (st.st_mode & 07777) == 0700;
}

static int settings_dir(const char *root, const char *plugin, const char *device, int create)
{
    char states[256], owner[256], instance[256];
    if (!plugin_id_valid(plugin, 1) || !plugin_id_valid(device, 0) ||
        !plugin_runtime_dir(root) ||
        snprintf(states, sizeof(states), "%s/state", root) >= (int)sizeof(states) ||
        !private_directory(states, create) ||
        snprintf(owner, sizeof(owner), "%s/%s", states, plugin) >= (int)sizeof(owner) ||
        !private_directory(owner, create) ||
        snprintf(instance, sizeof(instance), "%s/%s", owner, device) >= (int)sizeof(instance) ||
        !private_directory(instance, create)) return -1;
    return open(instance, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
}

int plugin_read_settings(const char *root, const char *plugin, const char *device,
                         const char *revision, char *settings)
{
    if (!plugin_id_valid(revision, 0)) return 0;
    int dir = settings_dir(root, plugin, device, 0);
    if (dir < 0) return 0;
    int fd = openat(dir, revision, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    close(dir);
    if (fd < 0) return 0;
    struct stat st;
    ssize_t got = -1;
    if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == 0 &&
        (st.st_mode & 07777) == 0600 && st.st_nlink == 1 &&
        st.st_size > 0 && st.st_size <= PLUGIN_SETTINGS_MAX) got = read(fd, settings, (size_t)st.st_size);
    close(fd);
    if (got <= 0 || got != st.st_size) return 0;
    settings[got] = 0;
    return (int)got;
}

int plugin_stage_settings(const char *root, const char *plugin, const char *device,
                          const char *revision, const char *settings, size_t len)
{
    struct statvfs space;
    if (!plugin_id_valid(revision, 0) || !len || len > PLUGIN_SETTINGS_MAX ||
        statvfs(root, &space) != 0 ||
        (uint64_t)space.f_bavail * space.f_frsize < (1536 + 32) * 1024) return 0;
    int dir = settings_dir(root, plugin, device, 1);
    if (dir < 0) return 0;
    int fd = openat(dir, revision, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    int ok = 0;
    if (fd >= 0) {
        size_t used = 0;
        while (used < len) {
            ssize_t written = write(fd, settings + used, len - used);
            if (written < 0 && errno == EINTR) continue;
            if (written <= 0) break;
            used += (size_t)written;
        }
        ok = used == len && fchmod(fd, 0600) == 0 && fsync(fd) == 0;
        if (close(fd) < 0) ok = 0;
        if (fsync(dir) < 0 && errno != EINVAL && errno != EOPNOTSUPP) ok = 0;
        if (!ok) unlinkat(dir, revision, 0);
    }
    close(dir);
    return ok;
}

void plugin_discard_settings(const char *root, const char *plugin, const char *device,
                              const char *revision)
{
    if (!plugin_id_valid(revision, 0)) return;
    int fd = settings_dir(root, plugin, device, 0);
    if (fd < 0) return;
    unlinkat(fd, revision, 0);
    close(fd);
}

void plugin_clean_settings(const char *root, const char *plugin, const char *device,
                           const char *keep, const char *previous)
{
    int fd = settings_dir(root, plugin, device, 0);
    if (fd < 0) return;
    DIR *dir = fdopendir(fd);
    if (!dir) {
        close(fd);
        return;
    }
    struct dirent *entry;
    while ((entry = readdir(dir))) {
        const char *name = entry->d_name;
        if (plugin_id_valid(name, 0) && strcmp(name, keep) && strcmp(name, previous))
            unlinkat(fd, name, 0);
    }
    closedir(dir);
}
