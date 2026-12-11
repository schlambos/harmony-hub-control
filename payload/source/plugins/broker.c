#define _GNU_SOURCE
#include "broker.h"
#include "wire.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <net/if.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

static int hex_nibble(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

void plugin_entropy_hex(char out_hex[65])
{
    static const char HEX[] = "0123456789abcdef";
    unsigned char raw[32];
    size_t got = 0;
    int fd = open("/dev/urandom", O_RDONLY);
    int i;
    memset(raw, 0, sizeof(raw));
    if (fd >= 0) {
        while (got < sizeof(raw)) {
            ssize_t n = read(fd, raw + got, sizeof(raw) - got);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            got += (size_t)n;
        }
        close(fd);
    }
    if (got < sizeof(raw)) {
        struct timespec ts;
        uint64_t mix = ((uint64_t)getpid() << 32) ^ (uint64_t)getppid();
        if (clock_gettime(CLOCK_REALTIME, &ts) == 0) {
            mix ^= ((uint64_t)ts.tv_sec << 20) ^ (uint64_t)ts.tv_nsec;
        }
        for (i = (int)got; i < (int)sizeof(raw); i++) {
            mix = mix * 6364136223846793005ULL + 1442695040888963407ULL;
            raw[i] = (unsigned char)(mix >> 56);
        }
    }
    for (i = 0; i < 32; i++) {
        out_hex[i * 2] = HEX[(raw[i] >> 4) & 0xF];
        out_hex[i * 2 + 1] = HEX[raw[i] & 0xF];
    }
    out_hex[64] = '\0';
}

int plugin_parse_mac(const char *s, unsigned char mac[6])
{
    int i;
    int all_zero = 1, all_ff = 1;
    if (!s || !mac) return -1;
    for (i = 0; i < 6; i++) {
        int hi = hex_nibble(s[i * 3]);
        int lo = hex_nibble(s[i * 3 + 1]);
        unsigned char b;
        if (hi < 0 || lo < 0) return -1;
        if (i < 5) {
            char sep = s[i * 3 + 2];
            if (sep != ':' && sep != '-') return -1;
        }
        b = (unsigned char)((hi << 4) | lo);
        mac[i] = b;
        if (b != 0x00) all_zero = 0;
        if (b != 0xFF) all_ff = 0;
    }
    if (s[17] != '\0') return -1;
    if (all_zero || all_ff || (mac[0] & 1)) return -1;
    return 0;
}

void plugin_format_mac(const unsigned char mac[6], char out[18])
{
    snprintf(out, 18, "%02x:%02x:%02x:%02x:%02x:%02x",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
}

int plugin_arp_lookup(const char *ip, char mac_out[18])
{
    struct in_addr ina;
    const char *path;
    FILE *f;
    char line[256];
    if (!ip || !mac_out || inet_pton(AF_INET, ip, &ina) != 1) return -1;
    path = getenv("MELODIOUS_PROC_NET_ARP");
    if (!path || !path[0]) path = "/proc/net/arp";
    f = fopen(path, "r");
    if (!f) return -1;
    if (fgets(line, sizeof(line), f)) {
        while (fgets(line, sizeof(line), f)) {
            char col_ip[64], col_flags[32], col_mac[32];
            unsigned char mac[6];
            unsigned flags = 0;
            if (sscanf(line, "%63s %*s %31s %31s", col_ip, col_flags, col_mac) != 3) continue;
            if (strcmp(col_ip, ip) != 0) continue;
            if (sscanf(col_flags, "%x", &flags) != 1 || flags == 0) continue;
            if (plugin_parse_mac(col_mac, mac) != 0) continue;
            plugin_format_mac(mac, mac_out);
            fclose(f);
            return 0;
        }
    }
    fclose(f);
    return -1;
}

static int wol_take_token(struct plugin_wol_limiter *lim, uint64_t now_ms)
{
    const unsigned max_burst = 8;
    const uint64_t refill_ms = 500;
    if (!lim) return 1;
    if (lim->last_ms == 0) {
        lim->last_ms = now_ms;
        lim->tokens = max_burst;
    } else if (now_ms > lim->last_ms) {
        uint64_t add = (now_ms - lim->last_ms) / refill_ms;
        if (add > 0) {
            unsigned updated = lim->tokens + (unsigned)(add > max_burst ? max_burst : add);
            lim->tokens = updated > max_burst ? max_burst : updated;
            lim->last_ms += add * refill_ms;
        }
    }
    if (lim->tokens == 0) return 0;
    lim->tokens--;
    return 1;
}

static int send_magic_to(const char *ifname, struct in_addr dst_ip, const unsigned char pkt[102])
{
    struct sockaddr_in dst;
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    int yes = 1;
    int sent = 0;
    if (fd < 0) return -1;
    (void)setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &yes, sizeof(yes));
#ifdef SO_BINDTODEVICE
    if (ifname && ifname[0]) {
        /* Root sets SO_BINDTODEVICE to force emission on Wi-Fi/USB-eth; ignore EPERM in unprivileged tests. */
        (void)setsockopt(fd, SOL_SOCKET, SO_BINDTODEVICE, ifname, (socklen_t)(strlen(ifname) + 1));
    }
#else
    (void)ifname;
#endif
    memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_addr = dst_ip;
    dst.sin_port = htons(9);
    if (sendto(fd, pkt, 102, 0, (struct sockaddr *)&dst, sizeof(dst)) == 102) sent++;
    dst.sin_port = htons(7);
    if (sendto(fd, pkt, 102, 0, (struct sockaddr *)&dst, sizeof(dst)) == 102) sent++;
    close(fd);
    return sent > 0 ? sent : -1;
}

/* Enumerate interfaces from /proc/net/dev and read their flags and broadcast
   address with ioctls. getifaddrs() would be shorter, but it walks netlink,
   which can block a supervisor that must never stop serving; the hub's own
   kernel and the emulator both answer these two ioctls immediately. */
static int each_broadcast_interface(int fd, char names[][IFNAMSIZ], struct in_addr bcast[], int max)
{
    FILE *f = fopen("/proc/net/dev", "r");
    char line[256];
    int count = 0;
    if (!f) return 0;
    if (!fgets(line, sizeof(line), f)) {
        fclose(f);
        return 0;
    }
    while (count < max && fgets(line, sizeof(line), f)) {
        struct ifreq ifr;
        char name[IFNAMSIZ];
        char *colon = strchr(line, ':');
        if (!colon) continue;
        *colon = '\0';
        memset(&ifr, 0, sizeof(ifr));
        if (sscanf(line, " %15s", name) != 1) continue;
        if (strcmp(name, "lo") == 0) continue;
        snprintf(ifr.ifr_name, IFNAMSIZ, "%s", name);
        if (ioctl(fd, SIOCGIFFLAGS, &ifr) != 0) continue;
        if ((ifr.ifr_flags & (IFF_UP | IFF_RUNNING)) != (IFF_UP | IFF_RUNNING)) continue;
        if (!(ifr.ifr_flags & IFF_BROADCAST)) continue;
        memset(&ifr, 0, sizeof(ifr));
        snprintf(ifr.ifr_name, IFNAMSIZ, "%s", name);
        if (ioctl(fd, SIOCGIFBRDADDR, &ifr) != 0) continue;
        if (ifr.ifr_broadaddr.sa_family != AF_INET) continue;
        snprintf(names[count], IFNAMSIZ, "%s", name);
        bcast[count] = ((const struct sockaddr_in *)&ifr.ifr_broadaddr)->sin_addr;
        count++;
    }
    fclose(f);
    return count;
}

int plugin_wol_send(struct plugin_wol_limiter *lim, uint64_t now_ms, const unsigned char mac[6])
{
    unsigned char pkt[102];
    char names[16][IFNAMSIZ];
    struct in_addr bcast[16];
    struct in_addr limited = {.s_addr = htonl(INADDR_BROADCAST)};
    int fd, count, i, sent_total = 0;
    if (!mac) return -EINVAL;
    if (!wol_take_token(lim, now_ms)) return -EAGAIN;
    memset(pkt, 0xFF, 6);
    for (i = 0; i < 16; i++) memcpy(pkt + 6 + i * 6, mac, 6);

    fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return -errno;
    count = each_broadcast_interface(fd, names, bcast, 16);
    close(fd);
    for (i = 0; i < count; i++) {
        if (send_magic_to(names[i], bcast[i], pkt) > 0) sent_total++;
        if (send_magic_to(names[i], limited, pkt) > 0) sent_total++;
    }
    if (sent_total == 0 && send_magic_to(NULL, limited, pkt) > 0) sent_total++;
    return sent_total;
}
