/*
 * Direct reads for what used to be BusyBox shell-outs (§2.5 of
 * REVIEW_PERSISTENT_HUB_CONNECTIONS.md).  One page render or one
 * /api/system-status poll no longer starts a shell, uname, cat, mount, ps,
 * awk or md5sum: it reads the kernel's own files and asks the kernel.
 *
 * The output is shaped like the BusyBox applets it replaces, because the web
 * UI shows it verbatim; tools/hub-emu compares the two on the emulator.
 */

#include "config_paths.h"
#include "sysread.h"
#include "io.h"
#include "proc.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <pwd.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>

/* The newest lines of a log are read from the end of the file, in bounded
   chunks: the init log is append-only and can be megabytes. */
#define SYSREAD_TAIL_CHUNK 4096
#define SYSREAD_TAIL_WINDOW (64 * 1024)
#define SYSREAD_TAIL_LINES 25

static void sr_append_text(char *out, size_t outlen, size_t *used, const char *text, size_t len) {
    size_t avail;
    if (*used + 1 >= outlen) return;
    avail = outlen - 1 - *used;
    if (len > avail) len = avail;
    memcpy(out + *used, text, len);
    *used += len;
    out[*used] = 0;
}

static void sr_append_str(char *out, size_t outlen, size_t *used, const char *text) {
    sr_append_text(out, outlen, used, text, strlen(text));
}

int sys_uname_text(char *out, size_t outlen) {
    struct utsname u;
    size_t used = 0;
    if (!out || !outlen) return -1;
    out[0] = 0;
    if (uname(&u) != 0) return -1;
    /* BusyBox `uname -a`: sysname nodename release version machine. */
    sr_append_str(out, outlen, &used, u.sysname);
    sr_append_str(out, outlen, &used, " ");
    sr_append_str(out, outlen, &used, u.nodename);
    sr_append_str(out, outlen, &used, " ");
    sr_append_str(out, outlen, &used, u.release);
    sr_append_str(out, outlen, &used, " ");
    sr_append_str(out, outlen, &used, u.version);
    sr_append_str(out, outlen, &used, " ");
    sr_append_str(out, outlen, &used, u.machine);
    sr_append_str(out, outlen, &used, "\n");
    return 0;
}

int sys_meminfo_text(char *out, size_t outlen) {
    if (!out || !outlen) return -1;
    out[0] = 0;
    return read_text("/proc/meminfo", out, outlen) == 0 ? 0 : -1;
}

/* /proc/mounts escapes space, tab, newline and backslash as \040 style. */
static void sr_unescape_mount_field(char *s) {
    char *w = s;
    while (*s) {
        if (*s == '\\' && s[1] >= '0' && s[1] <= '7' &&
            s[2] >= '0' && s[2] <= '7' && s[3] >= '0' && s[3] <= '7') {
            *w++ = (char)(((s[1] - '0') << 6) | ((s[2] - '0') << 3) | (s[3] - '0'));
            s += 4;
        } else {
            *w++ = *s++;
        }
    }
    *w = 0;
}

int sys_mounts_text(char *out, size_t outlen) {
    FILE *f;
    char line[8192];
    size_t used = 0;
    if (!out || !outlen) return -1;
    out[0] = 0;
    f = fopen("/proc/mounts", "r");
    if (!f) return -1;
    while (fgets(line, sizeof(line), f)) {
        /* Overlay and bind mounts carry very long option lists: keep the line
           whole rather than letting a field width cut it. */
        char dev[512], mnt[512], type[128], opts[4096];
        char *nl = strchr(line, '\n');
        char *save = NULL, *field;
        int got = 0;
        if (nl) *nl = 0;
        field = strtok_r(line, " ", &save);
        while (field && got < 4) {
            switch (got) {
            case 0: snprintf(dev, sizeof(dev), "%s", field); break;
            case 1: snprintf(mnt, sizeof(mnt), "%s", field); break;
            case 2: snprintf(type, sizeof(type), "%s", field); break;
            default: snprintf(opts, sizeof(opts), "%s", field); break;
            }
            got++;
            field = strtok_r(NULL, " ", &save);
        }
        if (got < 4) continue;
        sr_unescape_mount_field(dev);
        sr_unescape_mount_field(mnt);
        /* BusyBox `mount`: "<device> on <mountpoint> type <type> (<options>)". */
        sr_append_str(out, outlen, &used, dev);
        sr_append_str(out, outlen, &used, " on ");
        sr_append_str(out, outlen, &used, mnt);
        sr_append_str(out, outlen, &used, " type ");
        sr_append_str(out, outlen, &used, type);
        sr_append_str(out, outlen, &used, " (");
        sr_append_str(out, outlen, &used, opts);
        sr_append_str(out, outlen, &used, ")\n");
    }
    fclose(f);
    return 0;
}

static int sr_read_small_file(const char *path, char *out, size_t outlen) {
    FILE *f = fopen(path, "r");
    size_t n;
    if (!f) return -1;
    n = fread(out, 1, outlen - 1, f);
    fclose(f);
    out[n] = 0;
    return 0;
}

static long sr_proc_long_field(const char *path, const char *key, int field) {
    char text[512];
    const char *p;
    if (sr_read_small_file(path, text, sizeof(text)) != 0) return -1;
    p = strstr(text, key);
    if (!p) return -1;
    p += strlen(key);
    while (*p == ' ' || *p == '\t') p++;
    while (field > 0) {
        while (*p && *p != ' ' && *p != '\t') p++;
        while (*p == ' ' || *p == '\t') p++;
        field--;
    }
    return strtol(p, NULL, 10);
}

/* The command line, or [comm] for a kernel thread. */
static void sr_proc_command(pid_t pid, char *out, size_t outlen) {
    char path[64];
    int fd;
    ssize_t n;
    size_t i;
    snprintf(path, sizeof(path), "/proc/%ld/cmdline", (long)pid);
    fd = open(path, O_RDONLY);
    if (fd >= 0) {
        n = read(fd, out, outlen - 1);
        close(fd);
        if (n > 0) {
            for (i = 0; i + 1 < (size_t)n; i++) {
                if (out[i] == 0) out[i] = ' ';
            }
            out[n] = 0;
            if (out[0]) return;
        }
    }
    snprintf(path, sizeof(path), "/proc/%ld/stat", (long)pid);
    out[0] = 0;
    if (sr_read_small_file(path, out, outlen) == 0) {
        char *open_paren = strchr(out, '(');
        char *close_paren = strrchr(out, ')');
        if (open_paren && close_paren && close_paren > open_paren) {
            *close_paren = 0;
            snprintf(out, outlen, "[%s]", open_paren + 1);
            return;
        }
    }
    out[0] = 0;
}

static void sr_proc_user(pid_t pid, char *out, size_t outlen) {
    char path[64];
    long uid;
    struct passwd *pw;
    snprintf(path, sizeof(path), "/proc/%ld/status", (long)pid);
    uid = sr_proc_long_field(path, "Uid:", 0);
    if (uid < 0) {
        snprintf(out, outlen, "?");
        return;
    }
    pw = getpwuid((uid_t)uid);
    if (pw && pw->pw_name) snprintf(out, outlen, "%s", pw->pw_name);
    else snprintf(out, outlen, "%ld", uid);
}

/* Whether a /proc/<pid>/cmdline is the hub's engine. cmdline is
 * NUL-separated: "/usr/bin/lua\0main.lua\0--syslog\0...". */
int sys_cmdline_is_engine(const char *line, size_t n) {
    static const char engine[] = "/usr/bin/lua\0main.lua";
    return n >= sizeof(engine) - 1 && memcmp(line, engine, sizeof(engine) - 1) == 0;
}

/* Whether the hub's engine (luaworks: /usr/bin/lua main.lua ...) is a running
 * process: 1 or 0. -1 when it cannot be told: without /proc, or on a host
 * that has no /usr/bin/lua (a test build), where no answer would be true. */
int sys_engine_running(void) {
    DIR *d;
    struct dirent *de;
    int running = 0;
    if (access("/usr/bin/lua", X_OK) != 0) return -1;
    d = opendir("/proc");
    if (!d) return -1;
    while ((de = readdir(d)) != NULL) {
        char path[64], line[80];
        char *end;
        ssize_t n;
        int fd;
        long pid = strtol(de->d_name, &end, 10);
        if (*end || pid <= 0) continue;
        snprintf(path, sizeof(path), "/proc/%ld/cmdline", pid);
        fd = open(path, O_RDONLY);
        if (fd < 0) continue;
        n = read(fd, line, sizeof(line) - 1);
        close(fd);
        if (n <= 0) continue;
        if (sys_cmdline_is_engine(line, (size_t)n)) {
            running = 1;
            break;
        }
    }
    closedir(d);
    return running;
}

int sys_processes_text(char *out, size_t outlen) {
    DIR *d;
    struct dirent *de;
    pid_t pids[512];
    int count = 0, i, j;
    size_t used = 0;
    long ticks = sysconf(_SC_CLK_TCK);
    if (!out || !outlen) return -1;
    out[0] = 0;
    if (ticks <= 0) ticks = 100;
    d = opendir("/proc");
    if (!d) return -1;
    while ((de = readdir(d)) != NULL && count < (int)(sizeof(pids) / sizeof(pids[0]))) {
        char *end;
        long pid = strtol(de->d_name, &end, 10);
        if (*end || pid <= 0) continue;
        pids[count++] = (pid_t)pid;
    }
    closedir(d);
    for (i = 0; i < count; i++) {
        for (j = i + 1; j < count; j++) {
            if (pids[j] < pids[i]) {
                pid_t tmp = pids[i];
                pids[i] = pids[j];
                pids[j] = tmp;
            }
        }
    }
    /* BusyBox `ps`: the same header and columns. */
    sr_append_str(out, outlen, &used, "  PID USER       TIME COMMAND\n");
    for (i = 0; i < count; i++) {
        char path[64], stat_text[512], user[64], command[1024], row[1400];
        long utime, stime;
        unsigned long seconds;
        char time_text[32];
        const char *p;
        snprintf(path, sizeof(path), "/proc/%ld/stat", (long)pids[i]);
        if (sr_read_small_file(path, stat_text, sizeof(stat_text)) != 0) continue;
        p = strrchr(stat_text, ')');
        if (!p) continue;
        p++;
        /* After comm come state, ppid, pgrp, session, tty_nr, tpgid, flags,
           minflt, cminflt, majflt, cmajflt, utime, stime: utime and stime are
           the 12th and 13th tokens from here. */
        {
            char fields[512];
            char *token, *save = NULL;
            int index = 0;
            snprintf(fields, sizeof(fields), "%s", p);
            utime = 0;
            stime = 0;
            token = strtok_r(fields, " ", &save);
            while (token) {
                if (index == 12) utime = strtol(token, NULL, 10);
                if (index == 13) stime = strtol(token, NULL, 10);
                index++;
                token = strtok_r(NULL, " ", &save);
            }
        }
        seconds = (unsigned long)((utime + stime) / ticks);
        if (seconds >= 60UL * 60UL) {
            snprintf(time_text, sizeof(time_text), "%lu:%02lu:%02lu",
                seconds / 3600UL, (seconds / 60UL) % 60UL, seconds % 60UL);
        } else {
            snprintf(time_text, sizeof(time_text), "%lu:%02lu",
                seconds / 60UL, seconds % 60UL);
        }
        sr_proc_user(pids[i], user, sizeof(user));
        sr_proc_command(pids[i], command, sizeof(command));
        snprintf(row, sizeof(row), "%5ld %-10s %s %s\n", (long)pids[i], user, time_text, command);
        sr_append_str(out, outlen, &used, row);
    }
    return 0;
}

static unsigned long sr_sysfs_ulong(const char *ifname, const char *what) {
    char path[160], text[64];
    snprintf(path, sizeof(path), "/sys/class/net/%s/statistics/%s", ifname, what);
    if (sr_read_small_file(path, text, sizeof(text)) != 0) return 0;
    return strtoul(text, NULL, 10);
}

int sys_ifconfig_text(const char *ifname, char *out, size_t outlen) {
    struct ifaddrs *ifap = NULL, *ifa;
    struct ifreq ifr;
    int fd;
    char row[512];
    char hwaddr[32] = "", addr[32] = "", bcast[32] = "", mask[32] = "", text[64];
    char path[160];
    size_t used = 0;
    unsigned int flags = 0;
    int mtu = 0, metric = 0, txqlen = 0, have_addr = 0;

    if (!out || !outlen) return -1;
    out[0] = 0;
    if (!ifname || !ifname[0]) return -1;
    fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return -1;
    memset(&ifr, 0, sizeof(ifr));
    snprintf(ifr.ifr_name, sizeof(ifr.ifr_name), "%s", ifname);
    if (ioctl(fd, SIOCGIFFLAGS, &ifr) != 0) {
        /* No such interface: `ifconfig ath0 2>/dev/null` printed nothing. */
        close(fd);
        return -1;
    }
    flags = (unsigned int)ifr.ifr_flags;
    memset(&ifr, 0, sizeof(ifr));
    snprintf(ifr.ifr_name, sizeof(ifr.ifr_name), "%s", ifname);
    if (ioctl(fd, SIOCGIFMTU, &ifr) == 0) mtu = ifr.ifr_mtu;
    memset(&ifr, 0, sizeof(ifr));
    snprintf(ifr.ifr_name, sizeof(ifr.ifr_name), "%s", ifname);
    if (ioctl(fd, SIOCGIFMETRIC, &ifr) == 0) metric = ifr.ifr_metric;
    close(fd);

    snprintf(path, sizeof(path), "/sys/class/net/%s/address", ifname);
    if (sr_read_small_file(path, text, sizeof(text)) == 0) {
        char *nl = strchr(text, '\n');
        if (nl) *nl = 0;
        snprintf(hwaddr, sizeof(hwaddr), "%s", text);
        {
            char *p;
            for (p = hwaddr; *p; p++) *p = (char)toupper((unsigned char)*p);
        }
    }
    snprintf(path, sizeof(path), "/sys/class/net/%s/tx_queue_len", ifname);
    if (sr_read_small_file(path, text, sizeof(text)) == 0) txqlen = atoi(text);

    if (getifaddrs(&ifap) == 0) {
        for (ifa = ifap; ifa; ifa = ifa->ifa_next) {
            struct sockaddr_in *sin;
            if (!ifa->ifa_addr || !ifa->ifa_name || strcmp(ifa->ifa_name, ifname) != 0) continue;
            if (ifa->ifa_addr->sa_family != AF_INET) continue;
            sin = (struct sockaddr_in *)ifa->ifa_addr;
            snprintf(addr, sizeof(addr), "%s", inet_ntoa(sin->sin_addr));
            have_addr = 1;
            if (ifa->ifa_netmask) {
                sin = (struct sockaddr_in *)ifa->ifa_netmask;
                snprintf(mask, sizeof(mask), "%s", inet_ntoa(sin->sin_addr));
            }
            if (ifa->ifa_broadaddr) {
                sin = (struct sockaddr_in *)ifa->ifa_broadaddr;
                snprintf(bcast, sizeof(bcast), "%s", inet_ntoa(sin->sin_addr));
            }
        }
        freeifaddrs(ifap);
    }

    snprintf(row, sizeof(row), "%-10s Link encap:Ethernet  HWaddr %s  \n", ifname, hwaddr);
    sr_append_str(out, outlen, &used, row);
    if (have_addr) {
        snprintf(row, sizeof(row), "          inet addr:%s  Bcast:%s  Mask:%s\n",
            addr, bcast, mask);
        sr_append_str(out, outlen, &used, row);
    }
    snprintf(row, sizeof(row), "          %s%s%s%s%s  MTU:%d  Metric:%d\n",
        (flags & IFF_UP) ? "UP " : "",
        (flags & IFF_BROADCAST) ? "BROADCAST " : "",
        (flags & IFF_RUNNING) ? "RUNNING " : "",
        (flags & IFF_MULTICAST) ? "MULTICAST " : "",
        (flags & IFF_LOOPBACK) ? "LOOPBACK " : "",
        mtu, metric);
    sr_append_str(out, outlen, &used, row);
    snprintf(row, sizeof(row),
        "          RX packets:%lu errors:%lu dropped:%lu overruns:%lu frame:%lu\n",
        sr_sysfs_ulong(ifname, "rx_packets"), sr_sysfs_ulong(ifname, "rx_errors"),
        sr_sysfs_ulong(ifname, "rx_dropped"), sr_sysfs_ulong(ifname, "rx_over_errors"),
        sr_sysfs_ulong(ifname, "rx_frame_errors"));
    sr_append_str(out, outlen, &used, row);
    snprintf(row, sizeof(row),
        "          TX packets:%lu errors:%lu dropped:%lu overruns:%lu carrier:%lu\n",
        sr_sysfs_ulong(ifname, "tx_packets"), sr_sysfs_ulong(ifname, "tx_errors"),
        sr_sysfs_ulong(ifname, "tx_dropped"), sr_sysfs_ulong(ifname, "tx_over_errors"),
        sr_sysfs_ulong(ifname, "tx_carrier_errors"));
    sr_append_str(out, outlen, &used, row);
    snprintf(row, sizeof(row), "          collisions:%lu txqueuelen:%d \n",
        sr_sysfs_ulong(ifname, "collisions"), txqlen);
    sr_append_str(out, outlen, &used, row);
    snprintf(row, sizeof(row), "          RX bytes:%lu (%lu.%lu KiB)  TX bytes:%lu (%lu.%lu KiB)\n",
        sr_sysfs_ulong(ifname, "rx_bytes"), sr_sysfs_ulong(ifname, "rx_bytes") / 1024UL,
        (sr_sysfs_ulong(ifname, "rx_bytes") % 1024UL) * 10UL / 1024UL,
        sr_sysfs_ulong(ifname, "tx_bytes"), sr_sysfs_ulong(ifname, "tx_bytes") / 1024UL,
        (sr_sysfs_ulong(ifname, "tx_bytes") % 1024UL) * 10UL / 1024UL);
    sr_append_str(out, outlen, &used, row);
    return 0;
}

int sys_info_text(char *out, size_t outlen) {
    char section[8192];
    size_t used = 0;
    if (!out || !outlen) return -1;
    out[0] = 0;
    sr_append_str(out, outlen, &used, "--- uname ---\n");
    if (sys_uname_text(section, sizeof(section)) == 0) sr_append_str(out, outlen, &used, section);
    sr_append_str(out, outlen, &used, "\n--- memory ---\n");
    if (sys_meminfo_text(section, sizeof(section)) == 0) sr_append_str(out, outlen, &used, section);
    sr_append_str(out, outlen, &used, "\n--- mounts ---\n");
    if (sys_mounts_text(section, sizeof(section)) == 0) sr_append_str(out, outlen, &used, section);
    sr_append_str(out, outlen, &used, "\n--- processes ---\n");
    if (sys_processes_text(section, sizeof(section)) == 0) sr_append_str(out, outlen, &used, section);
    return 0;
}

/* The last `lines` records of a buffer, each ending in a newline (what awk's
   ring-buffer tail printed). */
static void sr_tail_text(const char *buf, size_t len, int lines, char *out, size_t outlen) {
    size_t start = 0, i, used = 0;
    int newlines = 0, records, skip, seen = 0;
    for (i = 0; i < len; i++) {
        if (buf[i] == '\n') newlines++;
    }
    records = newlines + (len > 0 && buf[len - 1] != '\n' ? 1 : 0);
    skip = records - lines;
    if (skip > 0) {
        while (start < len && seen < skip) {
            if (buf[start] == '\n') seen++;
            start++;
        }
    }
    sr_append_text(out, outlen, &used, buf + start, len - start);
    if (used && out[used - 1] != '\n') sr_append_str(out, outlen, &used, "\n");
}

int sys_log_tail(const char *path, int lines, char *out, size_t outlen) {
    static char window[SYSREAD_TAIL_WINDOW];
    int fd;
    struct stat st;
    size_t size, want, got = 0, start = 0;

    if (!out || !outlen) return -1;
    out[0] = 0;
    if (!path || lines <= 0) return -1;
    fd = open(path, O_RDONLY);
    if (fd < 0) return 0; /* `awk ... 2>/dev/null` printed nothing */
    if (fstat(fd, &st) != 0 || st.st_size <= 0) {
        close(fd);
        return 0; /* an empty file has no lines, like awk's */
    }
    size = (size_t)st.st_size;
    want = size < (size_t)SYSREAD_TAIL_WINDOW ? size : (size_t)SYSREAD_TAIL_WINDOW;
    if (lseek(fd, (off_t)(size - want), SEEK_SET) < 0) {
        close(fd);
        return -1;
    }
    while (got < want) {
        size_t chunk = want - got > SYSREAD_TAIL_CHUNK ? SYSREAD_TAIL_CHUNK : want - got;
        ssize_t n = read(fd, window + got, chunk);
        if (n <= 0) break;
        got += (size_t)n;
    }
    close(fd);
    if (got == 0) return 0;

    /* A window that starts mid-file starts mid-line: drop that partial head. */
    if (want < size) {
        while (start < got && window[start] != '\n') start++;
        if (start < got) start++;
    }
    sr_tail_text(window + start, got - start, lines, out, outlen);
    return 0;
}

/* logread | grep -i 'codex\|mqtt' | grep -v -F 'cmd: connect.statedigest?get' */
static void sr_append_filtered_syslog(char *out, size_t outlen, size_t *used) {
    char raw[16384];
    char *line, *save = NULL;
    char filtered[16384];
    size_t filtered_len = 0;
    if (run_cmd("logread 2>/dev/null", raw, sizeof(raw)) != 0 && !raw[0]) return;
    line = strtok_r(raw, "\n", &save);
    while (line) {
        if (contains_ci(line, "codex") || contains_ci(line, "mqtt")) {
            if (!strstr(line, "cmd: connect.statedigest?get")) {
                size_t len = strlen(line);
                if (filtered_len + len + 2 < sizeof(filtered)) {
                    memcpy(filtered + filtered_len, line, len);
                    filtered_len += len;
                    filtered[filtered_len++] = '\n';
                    filtered[filtered_len] = 0;
                }
            }
        }
        line = strtok_r(NULL, "\n", &save);
    }
    if (!filtered_len) return;
    /* Keep the newest 25 of the filtered lines. */
    {
        char tail[16384];
        tail[0] = 0;
        sr_tail_text(filtered, filtered_len, SYSREAD_TAIL_LINES, tail, sizeof(tail));
        sr_append_str(out, outlen, used, tail);
    }
}

static void sr_append_log_section(char *out, size_t outlen, size_t *used,
                               const char *header, const char *path) {
    char tail[8192];
    struct stat st;
    if (stat(path, &st) != 0) return;
    sr_append_str(out, outlen, used, header);
    sr_append_str(out, outlen, used, "\n");
    if (sys_log_tail(path, SYSREAD_TAIL_LINES, tail, sizeof(tail)) == 0) {
        sr_append_str(out, outlen, used, tail);
    }
    sr_append_str(out, outlen, used, "\n");
}

int sys_ram_log_sections(char *out, size_t outlen) {
    size_t used = 0;
    if (!out || !outlen) return -1;
    out[0] = 0;
    sr_append_log_section(out, outlen, &used, "--- startup log (newest lines) ---", INIT_LOG);
    sr_append_log_section(out, outlen, &used, "--- recovery log (newest lines) ---", RECOVERY_LOG);
    sr_append_log_section(out, outlen, &used, "--- Bluetooth keyboard log (newest lines) ---", BTHID_KEYBOARD_LOG);
    sr_append_log_section(out, outlen, &used, "--- IR event log (newest lines) ---", IR_EVENT_LOG);
    sr_append_str(out, outlen, &used, "--- local service syslog (newest lines) ---\n");
    sr_append_filtered_syslog(out, outlen, &used);
    return 0;
}

int sys_breadcrumb_section(char *out, size_t outlen) {
    struct stat st;
    if (!out || !outlen) return -1;
    out[0] = 0;
    if (stat(BREADCRUMB_LOG, &st) != 0) return 0;
    return sys_log_tail(BREADCRUMB_LOG, SYSREAD_TAIL_LINES, out, outlen);
}

int sys_backup_stamp(char *out, size_t outlen) {
    time_t now = time(NULL);
    struct tm tm_now;
    if (!out || !outlen) return -1;
    if (!localtime_r(&now, &tm_now)) return -1;
    return strftime(out, outlen, "%Y%m%d_%H%M%S", &tm_now) ? 0 : -1;
}

int sys_copy_file(const char *src, const char *dst) {
    int in, out_fd;
    struct stat st;
    char buf[8192];
    ssize_t n;
    if (!src || !dst) return -1;
    in = open(src, O_RDONLY);
    if (in < 0) return -1; /* cp ... 2>/dev/null: a missing source is skipped */
    if (fstat(in, &st) != 0) {
        close(in);
        return -1;
    }
    out_fd = open(dst, O_WRONLY | O_CREAT | O_TRUNC, st.st_mode & 0777);
    if (out_fd < 0) {
        close(in);
        return -1;
    }
    while ((n = read(in, buf, sizeof(buf))) > 0) {
        ssize_t written = 0;
        while (written < n) {
            ssize_t w = write(out_fd, buf + written, (size_t)(n - written));
            if (w < 0 && errno == EINTR) continue;
            if (w <= 0) {
                close(in);
                close(out_fd);
                return -1;
            }
            written += w;
        }
    }
    close(in);
    if (close(out_fd) != 0) return -1;
    return n < 0 ? -1 : 0;
}

/* ---------------------------------------------------------------------------
 * MD5 (RFC 1321), written here so file_md5() never shells out to BusyBox
 * md5sum.  tools/md5-test checks it against the RFC's own vectors.
 * ------------------------------------------------------------------------ */

struct sr_md5_ctx {
    uint32_t state[4];
    uint64_t count;
    unsigned char buffer[64];
};

static const uint32_t md5_k[64] = {
    0xd76aa478u, 0xe8c7b756u, 0x242070dbu, 0xc1bdceeeu,
    0xf57c0fafu, 0x4787c62au, 0xa8304613u, 0xfd469501u,
    0x698098d8u, 0x8b44f7afu, 0xffff5bb1u, 0x895cd7beu,
    0x6b901122u, 0xfd987193u, 0xa679438eu, 0x49b40821u,
    0xf61e2562u, 0xc040b340u, 0x265e5a51u, 0xe9b6c7aau,
    0xd62f105du, 0x02441453u, 0xd8a1e681u, 0xe7d3fbc8u,
    0x21e1cde6u, 0xc33707d6u, 0xf4d50d87u, 0x455a14edu,
    0xa9e3e905u, 0xfcefa3f8u, 0x676f02d9u, 0x8d2a4c8au,
    0xfffa3942u, 0x8771f681u, 0x6d9d6122u, 0xfde5380cu,
    0xa4beea44u, 0x4bdecfa9u, 0xf6bb4b60u, 0xbebfbc70u,
    0x289b7ec6u, 0xeaa127fau, 0xd4ef3085u, 0x04881d05u,
    0xd9d4d039u, 0xe6db99e5u, 0x1fa27cf8u, 0xc4ac5665u,
    0xf4292244u, 0x432aff97u, 0xab9423a7u, 0xfc93a039u,
    0x655b59c3u, 0x8f0ccc92u, 0xffeff47du, 0x85845dd1u,
    0x6fa87e4fu, 0xfe2ce6e0u, 0xa3014314u, 0x4e0811a1u,
    0xf7537e82u, 0xbd3af235u, 0x2ad7d2bbu, 0xeb86d391u
};

static const int md5_s[64] = {
    7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
    5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20,
    4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
    6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21
};

static uint32_t sr_md5_rol(uint32_t x, int c) {
    return (x << c) | (x >> (32 - c));
}

static void sr_md5_transform(struct sr_md5_ctx *ctx, const unsigned char block[64]) {
    uint32_t m[16];
    uint32_t a = ctx->state[0], b = ctx->state[1], c = ctx->state[2], d = ctx->state[3];
    int i;
    for (i = 0; i < 16; i++) {
        m[i] = (uint32_t)block[i * 4] | ((uint32_t)block[i * 4 + 1] << 8) |
               ((uint32_t)block[i * 4 + 2] << 16) | ((uint32_t)block[i * 4 + 3] << 24);
    }
    for (i = 0; i < 64; i++) {
        uint32_t f;
        int g;
        if (i < 16) { f = (b & c) | (~b & d); g = i; }
        else if (i < 32) { f = (d & b) | (~d & c); g = (5 * i + 1) % 16; }
        else if (i < 48) { f = b ^ c ^ d; g = (3 * i + 5) % 16; }
        else { f = c ^ (b | ~d); g = (7 * i) % 16; }
        {
            uint32_t tmp = d;
            d = c;
            c = b;
            b = b + sr_md5_rol(a + f + md5_k[i] + m[g], md5_s[i]);
            a = tmp;
        }
    }
    ctx->state[0] += a;
    ctx->state[1] += b;
    ctx->state[2] += c;
    ctx->state[3] += d;
}

static void sr_md5_init(struct sr_md5_ctx *ctx) {
    ctx->state[0] = 0x67452301u;
    ctx->state[1] = 0xefcdab89u;
    ctx->state[2] = 0x98badcfeu;
    ctx->state[3] = 0x10325476u;
    ctx->count = 0;
    memset(ctx->buffer, 0, sizeof(ctx->buffer));
}

static void sr_md5_update(struct sr_md5_ctx *ctx, const unsigned char *data, size_t len) {
    size_t have = (size_t)(ctx->count % 64);
    size_t i = 0;
    ctx->count += len;
    if (have) {
        size_t need = 64 - have;
        if (len < need) {
            memcpy(ctx->buffer + have, data, len);
            return;
        }
        memcpy(ctx->buffer + have, data, need);
        sr_md5_transform(ctx, ctx->buffer);
        i = need;
    }
    for (; i + 64 <= len; i += 64) sr_md5_transform(ctx, data + i);
    if (i < len) memcpy(ctx->buffer, data + i, len - i);
}

static void sr_md5_final(struct sr_md5_ctx *ctx, unsigned char digest[16]) {
    static const unsigned char pad[64] = {0x80};
    unsigned char length[8];
    uint64_t bits = ctx->count * 8;
    size_t have = (size_t)(ctx->count % 64);
    size_t pad_len = have < 56 ? 56 - have : 120 - have;
    int i;
    for (i = 0; i < 8; i++) length[i] = (unsigned char)((bits >> (8 * i)) & 0xff);
    sr_md5_update(ctx, pad, pad_len);
    sr_md5_update(ctx, length, 8);
    for (i = 0; i < 4; i++) {
        digest[i * 4] = (unsigned char)(ctx->state[i] & 0xff);
        digest[i * 4 + 1] = (unsigned char)((ctx->state[i] >> 8) & 0xff);
        digest[i * 4 + 2] = (unsigned char)((ctx->state[i] >> 16) & 0xff);
        digest[i * 4 + 3] = (unsigned char)((ctx->state[i] >> 24) & 0xff);
    }
}

static void sr_md5_hex(const unsigned char digest[16], char *out) {
    static const char hexd[] = "0123456789abcdef";
    int i;
    for (i = 0; i < 16; i++) {
        out[i * 2] = hexd[(digest[i] >> 4) & 15];
        out[i * 2 + 1] = hexd[digest[i] & 15];
    }
    out[32] = 0;
}

int md5_buffer_hex(const unsigned char *data, size_t len, char *out, size_t outlen) {
    struct sr_md5_ctx ctx;
    unsigned char digest[16];
    if (!out || outlen < 33) return -1;
    sr_md5_init(&ctx);
    if (len) sr_md5_update(&ctx, data, len);
    sr_md5_final(&ctx, digest);
    sr_md5_hex(digest, out);
    return 0;
}

int md5_file_hex(const char *path, char *out, size_t outlen) {
    struct sr_md5_ctx ctx;
    unsigned char digest[16];
    unsigned char buf[8192];
    FILE *f;
    size_t n;
    if (!path || !out || outlen < 33) return -1;
    f = fopen(path, "rb");
    if (!f) return -1;
    sr_md5_init(&ctx);
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) sr_md5_update(&ctx, buf, n);
    if (ferror(f)) {
        fclose(f);
        return -1;
    }
    fclose(f);
    sr_md5_final(&ctx, digest);
    sr_md5_hex(digest, out);
    return 0;
}
