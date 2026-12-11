/* Unit tests for the hub-side broker (payload/source/plugins/broker.c): the
 * Wake-on-LAN and ARP calls an unprivileged worker asks plugin-service for.
 *
 * These are the checks the old codex_webos daemon's own Wake-on-LAN test made
 * (tools/webos/wol_test.c now only checks that the webOS worker *asks*): the
 * magic packet bytes, interface binding, skipping loopback and down interfaces,
 * and still reaching the TV when the cloud blocker makes 255.255.255.255
 * unreachable. Network syscalls are replaced by fakes, so no packet is ever
 * sent.
 *
 *   cc -std=gnu99 -I payload/source tools/plugins/broker_test.c && ./a.out
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <net/if.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

struct fake_if {
    const char *name;
    const char *brd;
    unsigned flags;
};

#define MAX_FAKE_IFS 8
#define MAX_SENT 64
#define FAKE_FD_BASE 500

static struct fake_if fake_ifs[MAX_FAKE_IFS];
static int fake_nifs;
static int fail_global_broadcast;
static int fail_everything;

struct sent_pkt {
    char dev[IFNAMSIZ];
    int broadcast;
    char dst[INET_ADDRSTRLEN];
    int port;
    size_t len;
    unsigned char data[128];
    int ok;
};
static struct sent_pkt sent[MAX_SENT];
static int nsent;

struct fake_sock {
    int open;
    int broadcast;
    char dev[IFNAMSIZ];
};
static struct fake_sock socks[32];

static int fake_socket(int dom, int type, int proto)
{
    int i;
    (void)dom; (void)type; (void)proto;
    for (i = 0; i < 32; i++) {
        if (!socks[i].open) {
            memset(&socks[i], 0, sizeof(socks[i]));
            socks[i].open = 1;
            return FAKE_FD_BASE + i;
        }
    }
    errno = EMFILE;
    return -1;
}

static int fake_close(int fd)
{
    if (fd >= FAKE_FD_BASE && fd < FAKE_FD_BASE + 32) {
        socks[fd - FAKE_FD_BASE].open = 0;
        return 0;
    }
    return close(fd);
}

static int fake_setsockopt(int fd, int level, int opt, const void *val, socklen_t len)
{
    struct fake_sock *s;
    if (fd < FAKE_FD_BASE || fd >= FAKE_FD_BASE + 32) return 0;
    s = &socks[fd - FAKE_FD_BASE];
    if (level == SOL_SOCKET && opt == SO_BROADCAST && len >= (socklen_t)sizeof(int))
        s->broadcast = *(const int *)val;
#ifdef SO_BINDTODEVICE
    if (level == SOL_SOCKET && opt == SO_BINDTODEVICE && val && len > 0)
        snprintf(s->dev, sizeof(s->dev), "%.*s", (int)len, (const char *)val);
#endif
    return 0;
}

static ssize_t fake_sendto(int fd, const void *buf, size_t len, int flags,
                           const struct sockaddr *addr, socklen_t alen)
{
    struct fake_sock *s;
    const struct sockaddr_in *sa = (const struct sockaddr_in *)addr;
    char dst[INET_ADDRSTRLEN] = "";
    int fail;
    (void)flags; (void)alen;
    if (fd < FAKE_FD_BASE || fd >= FAKE_FD_BASE + 32) { errno = EBADF; return -1; }
    s = &socks[fd - FAKE_FD_BASE];
    inet_ntop(AF_INET, &sa->sin_addr, dst, sizeof(dst));
    fail = fail_everything || (fail_global_broadcast && !strcmp(dst, "255.255.255.255"));
    if (nsent < MAX_SENT) {
        struct sent_pkt *p = &sent[nsent++];
        memset(p, 0, sizeof(*p));
        snprintf(p->dev, sizeof(p->dev), "%s", s->dev);
        p->broadcast = s->broadcast;
        snprintf(p->dst, sizeof(p->dst), "%s", dst);
        p->port = ntohs(sa->sin_port);
        p->len = len;
        if (len <= sizeof(p->data)) memcpy(p->data, buf, len);
        p->ok = !fail;
    }
    if (fail) { errno = ENETUNREACH; return -1; }
    return (ssize_t)len;
}

/* The broker walks /proc/net/dev and asks ioctl() for each interface's flags
 * and broadcast address. */
static FILE *fake_fopen(const char *path, const char *mode)
{
    if (!strcmp(path, "/proc/net/dev")) {
        static char text[1024];
        size_t used = (size_t)snprintf(text, sizeof(text),
            "Inter-|   Receive\n face |bytes\n");
        int i;
        for (i = 0; i < fake_nifs; i++)
            used += (size_t)snprintf(text + used, sizeof(text) - used, "%6s: 0 0 0 0 0 0 0 0\n",
                                     fake_ifs[i].name);
        return fmemopen(text, used, "r");
    }
    return fopen(path, mode);
}

static int fake_ioctl(int fd, unsigned long request, void *arg)
{
    struct ifreq *ifr = arg;
    int i;
    (void)fd;
    for (i = 0; i < fake_nifs; i++) {
        if (strcmp(fake_ifs[i].name, ifr->ifr_name) != 0) continue;
        if (request == SIOCGIFFLAGS) {
            ifr->ifr_flags = (short)fake_ifs[i].flags;
            return 0;
        }
        if (request == SIOCGIFBRDADDR) {
            struct sockaddr_in *b = (struct sockaddr_in *)&ifr->ifr_broadaddr;
            memset(b, 0, sizeof(*b));
            b->sin_family = AF_INET;
            inet_pton(AF_INET, fake_ifs[i].brd, &b->sin_addr);
            return 0;
        }
    }
    errno = ENODEV;
    return -1;
}

#define socket fake_socket
#define close fake_close
#define setsockopt fake_setsockopt
#define sendto fake_sendto
#define fopen fake_fopen
#define ioctl fake_ioctl
#include "../../payload/source/plugins/broker.c"
#undef socket
#undef close
#undef setsockopt
#undef sendto
#undef fopen
#undef ioctl

static int fails;
#define CHECK(cond, msg) do { \
    if (!(cond)) { fprintf(stderr, "FAIL: %s\n", msg); fails++; } \
    else { printf("ok: %s\n", msg); } \
} while (0)

static int is_magic_packet(const unsigned char *buf, size_t len, const unsigned char mac[6])
{
    int i;
    if (len != 102) return 0;
    for (i = 0; i < 6; i++) if (buf[i] != 0xff) return 0;
    for (i = 0; i < 16; i++)
        if (memcmp(buf + 6 + i * 6, mac, 6) != 0) return 0;
    return 1;
}

int main(void)
{
    const unsigned char want[6] = { 0xaa, 0xbb, 0xcc, 0x11, 0x22, 0x33 };
    unsigned char mac[6];
    char text[18];
    struct plugin_wol_limiter lim = {0};
    int i, subnet_ok = 0, loopback_seen = 0, down_seen = 0, bound_ok = 1, rc;

    /* 1. MAC parsing: the broker accepts only a unicast, non-zero address. */
    CHECK(plugin_parse_mac("aa:bb:cc:11:22:33", mac) == 0 && !memcmp(mac, want, 6), "colon MAC");
    CHECK(plugin_parse_mac("AA-BB-CC-11-22-33", mac) == 0 && !memcmp(mac, want, 6), "dash MAC, any case");
    CHECK(plugin_parse_mac("00:00:00:00:00:00", mac) != 0, "all-zero MAC rejected");
    CHECK(plugin_parse_mac("ff:ff:ff:ff:ff:ff", mac) != 0, "broadcast MAC rejected");
    CHECK(plugin_parse_mac("01:00:5e:00:00:01", mac) != 0, "multicast MAC rejected");
    CHECK(plugin_parse_mac("aa:bb:cc:11:22", mac) != 0, "short MAC rejected");
    CHECK(plugin_parse_mac("aa:bb:cc:11:22:33:44", mac) != 0, "long MAC rejected");
    CHECK(plugin_parse_mac("aa.bb.cc.11.22.33", mac) != 0, "other separators rejected");
    plugin_format_mac(want, text);
    CHECK(!strcmp(text, "aa:bb:cc:11:22:33"), "MACs are formatted lowercase");

    /* 2. Subnet broadcast reaches the TV when the cloud blocker makes the
     * limited broadcast (255.255.255.255) unreachable. */
    fake_nifs = 3;
    fake_ifs[0] = (struct fake_if){ "lo", "127.255.255.255", IFF_UP | IFF_RUNNING | IFF_LOOPBACK };
    fake_ifs[1] = (struct fake_if){ "eth0", "192.168.1.255", IFF_UP | IFF_RUNNING | IFF_BROADCAST };
    fake_ifs[2] = (struct fake_if){ "wlan0", "192.168.1.255", IFF_UP | IFF_BROADCAST }; /* not running */
    fail_global_broadcast = 1;
    nsent = 0;
    rc = plugin_wol_send(&lim, 1000, want);
    CHECK(rc > 0, "Wake-on-LAN succeeds via subnet broadcast when the default route is blocked");
    for (i = 0; i < nsent; i++) {
        if (!strcmp(sent[i].dst, "192.168.1.255") && sent[i].ok) {
            CHECK(sent[i].broadcast == 1, "SO_BROADCAST set on the subnet packet");
            CHECK(is_magic_packet(sent[i].data, sent[i].len, want), "valid 102-byte magic packet");
            if (strcmp(sent[i].dev, "eth0") != 0) bound_ok = 0;
            subnet_ok++;
        }
        if (!strcmp(sent[i].dst, "127.255.255.255")) loopback_seen = 1;
        if (!strcmp(sent[i].dev, "wlan0")) down_seen = 1;
    }
    CHECK(subnet_ok == 2, "sent the subnet broadcast on ports 9 and 7");
    CHECK(bound_ok, "subnet packets are bound to the running interface (SO_BINDTODEVICE)");
    CHECK(!loopback_seen, "skipped the loopback interface");
    CHECK(!down_seen, "skipped the interface that is not running");

    /* 3. With no interface information at all, the limited broadcast is the fallback. */
    fake_nifs = 0;
    fail_global_broadcast = 0;
    nsent = 0;
    memset(&lim, 0, sizeof(lim));
    rc = plugin_wol_send(&lim, 1000, want);
    CHECK(rc > 0 && nsent >= 1 && !strcmp(sent[0].dst, "255.255.255.255"), "falls back to 255.255.255.255");

    /* 4. Nothing can be sent: the count is zero, never a made-up success. */
    fake_nifs = 1;
    fake_ifs[0] = (struct fake_if){ "eth0", "192.168.1.255", IFF_UP | IFF_RUNNING | IFF_BROADCAST };
    fail_everything = 1;
    memset(&lim, 0, sizeof(lim));
    rc = plugin_wol_send(&lim, 1000, want);
    CHECK(rc == 0, "reports zero packets when every send fails");
    fail_everything = 0;

    /* 5. Rate limit: a burst of 8, then wait; one more every 500 ms. */
    memset(&lim, 0, sizeof(lim));
    for (i = 0; i < 8; i++) rc = plugin_wol_send(&lim, 5000, want);
    CHECK(rc >= 0, "an 8-request burst is allowed");
    CHECK(plugin_wol_send(&lim, 5000, want) == -EAGAIN, "the ninth request is rate limited");
    CHECK(plugin_wol_send(&lim, 5600, want) >= 0, "a token refills after 500 ms");

    /* 6. ARP lookup reads only the file it is told to (a test seam). */
    {
        char path[] = "/tmp/broker-arp-XXXXXX";
        int fd = mkstemp(path);
        const char *table =
            "IP address       HW type     Flags       HW address            Mask     Device\n"
            "192.168.1.40     0x1         0x2         AA:BB:CC:11:22:33     *        wlan0\n"
            "192.168.1.41     0x1         0x0         AA:BB:CC:11:22:44     *        wlan0\n";
        CHECK(fd >= 0, "temp ARP table");
        if (fd >= 0) {
            (void)!write(fd, table, strlen(table));
            close(fd);
            setenv("MELODIOUS_PROC_NET_ARP", path, 1);
            CHECK(plugin_arp_lookup("192.168.1.40", text) == 0 && !strcmp(text, "aa:bb:cc:11:22:33"),
                  "ARP finds a complete entry");
            CHECK(plugin_arp_lookup("192.168.1.41", text) != 0, "ARP ignores an incomplete entry (flags 0)");
            CHECK(plugin_arp_lookup("192.168.1.99", text) != 0, "ARP misses an unknown host");
            CHECK(plugin_arp_lookup("not-an-ip", text) != 0, "ARP refuses a non-address");
            unsetenv("MELODIOUS_PROC_NET_ARP");
            unlink(path);
        }
    }

    if (fails) {
        fprintf(stderr, "plugin broker_test: %d failure(s)\n", fails);
        return 1;
    }
    printf("plugin broker_test: ALL CHECKS PASSED\n");
    return 0;
}
