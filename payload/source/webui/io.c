#include "config_paths.h"
#include "io.h"

void chomp(char *s) {
    size_t n = strlen(s);
    while (n && (s[n - 1] == '\n' || s[n - 1] == '\r' || s[n - 1] == ' ' || s[n - 1] == '\t')) {
        s[--n] = 0;
    }
}

int read_text(const char *path, char *out, size_t outlen) {
    FILE *f = fopen(path, "r");
    size_t n;
    if (!f) {
        if (outlen) out[0] = 0;
        return -1;
    }
    n = fread(out, 1, outlen - 1, f);
    out[n] = 0;
    fclose(f);
    return (int)n;
}

/* Does the file contain needle? Read in 4 KB blocks, carrying the last
   strlen(needle)-1 bytes over, so the file's size never matters: the setup
   checks below run on DeviceList.json, which is one line of up to a megabyte,
   at start-up on a 32 MB hub. 0 for a missing file or a needle over 63 bytes. */
int file_has_text(const char *path, const char *needle) {
    char buf[4096 + 64];
    size_t need = needle ? strlen(needle) : 0, keep = 0, got;
    int found = 0;
    FILE *f;
    if (need == 0 || need >= 64) return 0;
    f = fopen(path, "rb");
    if (!f) return 0;
    while (!found && (got = fread(buf + keep, 1, 4096, f)) > 0) {
        size_t total = keep + got, i;
        /* A NUL in the file would end strstr early: it cannot be part of a
           match, so it becomes a byte that isn't either. */
        for (i = keep; i < total; i++) if (buf[i] == 0) buf[i] = '\n';
        buf[total] = 0;
        found = strstr(buf, needle) != NULL;
        keep = total < need - 1 ? total : need - 1;
        memmove(buf, buf + total - keep, keep);
    }
    fclose(f);
    return found;
}

char *read_file_alloc(const char *path, size_t maxlen, size_t *outlen) {
    FILE *f = fopen(path, "rb");
    char *buf;
    long n;
    size_t got;
    if (outlen) *outlen = 0;
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NULL;
    }
    n = ftell(f);
    if (n < 0 || (size_t)n > maxlen) {
        fclose(f);
        return NULL;
    }
    rewind(f);
    buf = (char *)malloc((size_t)n + 1);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    got = fread(buf, 1, (size_t)n, f);
    fclose(f);
    buf[got] = 0;
    if (outlen) *outlen = got;
    return buf;
}

/* Atomic replace via "<path>.new" + rename. Every write error (fwrite,
   the appended newline, fflush, fclose) is checked: on any failure the
   temp file is removed and the old file is left exactly as it was, so a
   full /data can never replace a good config with a truncated one (B5).
   file_mode >= 0 creates the temp file with that mode from the start
   (0600 for files holding secrets, B15); -1 keeps the default. */
int write_file_atomic_ex(const char *path, const char *data, size_t len,
                                int append_newline, int file_mode) {
    char tmp[256];
    FILE *f;
    int fd, ok = 1;
    if (snprintf(tmp, sizeof(tmp), "%s.new", path) >= (int)sizeof(tmp)) return -1;
    fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, file_mode >= 0 ? (mode_t)file_mode : 0666);
    if (fd < 0) return -1;
    if (file_mode >= 0) fchmod(fd, (mode_t)file_mode);
    f = fdopen(fd, "wb");
    if (!f) {
        close(fd);
        unlink(tmp);
        return -1;
    }
    if (len && fwrite(data, 1, len, f) != len) ok = 0;
    if (ok && append_newline && fputc('\n', f) == EOF) ok = 0;
    if (ok && fflush(f) != 0) ok = 0;
    if (fclose(f) != 0) ok = 0;
    if (!ok) {
        unlink(tmp);
        return -1;
    }
    if (rename(tmp, path) != 0) {
        unlink(tmp);
        return -1;
    }
    sync();
    return 0;
}

int write_file_atomic(const char *path, const char *data, size_t len) {
    return write_file_atomic_ex(path, data, len, 1, -1);
}

/* Binary payloads (staged PNGs): no trailing newline is appended. */
int write_file_atomic_binary(const char *path, const char *data, size_t len) {
    return write_file_atomic_ex(path, data, len, 0, -1);
}

/* Files holding secrets (sign-in, MQTT, Wi-Fi): the temp file is 0600
   from creation, never world-readable in between (B15). */
int write_file_atomic_secret(const char *path, const char *data, size_t len) {
    return write_file_atomic_ex(path, data, len, 1, 0600);
}

int config_line_value(const char *raw, const char *key, char *out, size_t outlen) {
    size_t keylen = strlen(key), n;
    const char *p = raw, *v, *e;
    if (!outlen) return 0;
    out[0] = 0;
    while (p && *p) {
        if (strncmp(p, key, keylen) == 0 && p[keylen] == '=') {
            v = p + keylen + 1;
            e = strchr(v, '\n');
            if (!e) e = v + strlen(v);
            n = (size_t)(e - v);
            if (n >= outlen) n = outlen - 1;
            memcpy(out, v, n);
            out[n] = 0;
            chomp(out);
            return 1;
        }
        p = strchr(p, '\n');
        if (p) p++;
    }
    return 0;
}

void clean_config_value(char *s) {
    while (*s) {
        if (*s == '\n' || *s == '\r' || *s == '\t') *s = ' ';
        s++;
    }
}

void remove_tree_simple(const char *path) {
    struct stat st;
    if (lstat(path, &st) != 0) return;
    if (S_ISDIR(st.st_mode)) {
        DIR *d = opendir(path);
        struct dirent *de;
        if (d) {
            while ((de = readdir(d)) != NULL) {
                char child[512];
                if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
                snprintf(child, sizeof(child), "%s/%s", path, de->d_name);
                remove_tree_simple(child);
            }
            closedir(d);
        }
        rmdir(path);
    } else {
        unlink(path);
    }
}

int safe_label(const char *s) {
    const unsigned char *p = (const unsigned char *)s;
    if (!s[0]) return 0;
    while (*p) {
        if (*p < 32 || *p == 127) return 0;
        if (*p == '"' || *p == '\\') return 0;
        p++;
    }
    return 1;
}

int safe_run_id(const char *s) {
    const unsigned char *p = (const unsigned char *)s;
    size_t n = strlen(s);
    if (n == 0 || n > 96) return 0;
    while (*p) {
        if (!isalnum(*p) && *p != '_' && *p != '-' && *p != '.') return 0;
        p++;
    }
    return 1;
}


int sbuf_append(struct sbuf *sb, const char *s, size_t n) {
    size_t need;
    if (n > SIZE_MAX - sb->len - 1) return -1; /* would wrap (B12) */
    need = sb->len + n + 1;
    if (need > sb->cap) {
        size_t cap = sb->cap ? sb->cap : 256;
        char *next;
        while (cap < need) {
            if (cap > SIZE_MAX / 2) { cap = need; break; }
            cap *= 2;
        }
        next = (char *)realloc(sb->buf, cap);
        if (!next) return -1;
        sb->buf = next;
        sb->cap = cap;
    }
    memcpy(sb->buf + sb->len, s, n);
    sb->len += n;
    sb->buf[sb->len] = 0;
    return 0;
}

unsigned int resource_hash(const char *data, size_t len) {
    unsigned int hash = 2166136261u;
    size_t i;
    for (i = 0; i < len; i++) {
        hash ^= (unsigned char)data[i];
        hash *= 16777619u;
    }
    return hash;
}

int resource_hash_file(const char *path, size_t maxlen, unsigned int *hash_out, size_t *len_out) {
    FILE *f;
    unsigned char buf[4096];
    unsigned int hash = 2166136261u;
    size_t total = 0, n, i;
    if (hash_out) *hash_out = 0;
    if (len_out) *len_out = 0;
    if (!path) return -1;
    f = fopen(path, "rb");
    if (!f) return -1;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) {
        if (n > maxlen - total) {
            fclose(f);
            return -1;
        }
        for (i = 0; i < n; i++) {
            hash ^= buf[i];
            hash *= 16777619u;
        }
        total += n;
    }
    if (ferror(f)) {
        fclose(f);
        return -1;
    }
    fclose(f);
    if (hash_out) *hash_out = hash;
    if (len_out) *len_out = total;
    return 0;
}

static int io_meminfo_kb_line(const char *line, const char *key, long *out) {
    size_t klen = strlen(key);
    char *end = NULL;
    long val;
    if (strncmp(line, key, klen) != 0 || line[klen] != ':') return 0;
    errno = 0;
    val = strtol(line + klen + 1, &end, 10);
    if (errno != 0 || !end || end == line + klen + 1 || val < 0) return 0;
    *out = val;
    return 1;
}

int sys_memory_kb_from(const char *path, long *total_kb, long *usable_kb) {
    FILE *f;
    char line[128];
    long total = -1, free_kb = 0, inact_file = 0, sreclaim = 0, avail = 0;
    int has_avail = 0;
    if (total_kb) *total_kb = 0;
    if (usable_kb) *usable_kb = 0;
    if (!path) return -1;
    f = fopen(path, "r");
    if (!f) return -1;
    while (fgets(line, sizeof(line), f)) {
        if (io_meminfo_kb_line(line, "MemTotal", &total)) continue;
        if (io_meminfo_kb_line(line, "MemAvailable", &avail)) { has_avail = 1; continue; }
        if (io_meminfo_kb_line(line, "MemFree", &free_kb)) continue;
        if (io_meminfo_kb_line(line, "Inactive(file)", &inact_file)) continue;
        if (io_meminfo_kb_line(line, "SReclaimable", &sreclaim)) continue;
    }
    fclose(f);
    if (total <= 0) return -1;
    if (total_kb) *total_kb = total;
    if (usable_kb) {
        *usable_kb = has_avail ? avail : (free_kb + inact_file + sreclaim);
    }
    return 0;
}

int sys_memory_kb(long *total_kb, long *usable_kb) {
    return sys_memory_kb_from(PROC_MEMINFO_PATH, total_kb, usable_kb);
}

int safe_device_id(const char *value) {
    size_t i, n = strlen(value);
    if (n == 0 || n > 18) return 0;
    for (i = 0; i < n; i++) {
        if (!isdigit((unsigned char)value[i])) return 0;
    }
    return 1;
}

int safe_activity_id(const char *value) {
    char *end;
    long id;
    if (!value || !value[0]) return 0;
    errno = 0;
    id = strtol(value, &end, 10);
    if (errno != 0 || *end != 0) return 0;
    return id >= -1;
}

long long now_unix_ms(void) {
    struct timeval tv;
    if (gettimeofday(&tv, NULL) != 0) return (long long)time(NULL) * 1000LL;
    return (long long)tv.tv_sec * 1000LL + (long long)(tv.tv_usec / 1000);
}

void copy_text(char *out, size_t outlen, const char *value) {
    if (!out || !outlen) return;
    strncpy(out, value ? value : "", outlen - 1);
    out[outlen - 1] = 0;
}

int contains_ci(const char *haystack, const char *needle) {
    size_t n;
    if (!haystack || !needle || !needle[0]) return 0;
    n = strlen(needle);
    while (*haystack) {
        if (strncasecmp(haystack, needle, n) == 0) return 1;
        haystack++;
    }
    return 0;
}

char *trim_in_place(char *s) {
    char *end;
    while (*s && isspace((unsigned char)*s)) s++;
    end = s + strlen(s);
    while (end > s && isspace((unsigned char)end[-1])) *--end = 0;
    return s;
}

/* strcasestr, which this C library hides without _GNU_SOURCE. */
const char *ci_find(const char *hay, const char *needle) {
    size_t n = strlen(needle);
    for (; hay && *hay; hay++) if (strncasecmp(hay, needle, n) == 0) return hay;
    return NULL;
}

/* A credentials file written aside and renamed: the old file's mode kept
 * (0600 for a new one), synced before the rename, nothing appended. */
int write_credentials_atomic(const char *path, const char *data, size_t len) {
    char tmp[256];
    struct stat st;
    mode_t mode = stat(path, &st) == 0 ? (st.st_mode & 0777) : 0600;
    size_t done = 0;
    int fd;
    snprintf(tmp, sizeof(tmp), "%s.new", path);
    fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return -1;
    fchmod(fd, mode);
    while (done < len) {
        ssize_t n = write(fd, data + done, len - done);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { close(fd); unlink(tmp); return -1; }
        done += (size_t)n;
    }
    if (fsync(fd) != 0 || close(fd) != 0 || rename(tmp, path) != 0) { unlink(tmp); return -1; }
    return 0;
}

