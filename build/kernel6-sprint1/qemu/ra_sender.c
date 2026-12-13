/* ra_sender.c - test peer for the ula QEMU gate (Matter step 1b, D13).
 *
 * Sends Router Advertisements on an interface every 700 ms, forever:
 * router lifetime 1800 s, and two on-link autonomous prefixes side by
 * side - a ULA (fd00:1111::/64) and a global (2001:db8:1::/64) - so the
 * hub guest can prove the egress guard accepts the ULA prefix (SLAAC
 * address + route) while never using the global one. It also carries a
 * Route Information Option (RFC 4191, PR #533) for an OFF-LINK ULA prefix
 * (fd11:22::/64) routed through the sender itself, as a Thread border
 * router advertises its mesh prefix: the hub has no address and no
 * on-link route in fd11:22::/64, so only the RIO route can reach a host
 * there. Source is the caller's link-local address; the source
 * link-layer option carries the interface MAC. Hop limit is 255, as
 * receivers require of RAs.
 *
 * Usage: ra_sender IFACE SRC_IPV6 [SECONDS]
 * With SECONDS, stops advertising after that long (the gate's sustained
 * phase then proves the pruned state holds with no RA arriving).
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <linux/if_packet.h>
#include <net/if.h>
#include <netinet/icmp6.h>
#include <netinet/in.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

static uint16_t cksum(const void *buf, size_t len, uint32_t sum)
{
    const uint16_t *p = buf;
    while (len > 1) {
        sum += ntohs(*p++);
        len -= 2;
    }
    if (len)
        sum += ((const uint8_t *)p)[0] << 8;
    while (sum >> 16)
        sum = (sum & 0xffff) + (sum >> 16);
    return htons((uint16_t)~sum);
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v;
}

static void pio(uint8_t *p, const char *prefix)
{
    struct in6_addr a;
    if (inet_pton(AF_INET6, prefix, &a) != 1) {
        fprintf(stderr, "bad prefix %s\n", prefix);
        exit(1);
    }
    p[0] = ND_OPT_PREFIX_INFORMATION;
    p[1] = 4;              /* 32 bytes */
    p[2] = 64;             /* prefix length */
    p[3] = 0xc0;           /* L + A: on-link, autonomous (SLAAC) */
    put32(p + 4, 86400);   /* valid lifetime */
    put32(p + 8, 3600);    /* preferred lifetime */
    memset(p + 12, 0, 4);  /* reserved */
    memcpy(p + 16, &a, 16);
}

#ifndef ND_OPT_ROUTE_INFO
#define ND_OPT_ROUTE_INFO 24   /* RFC 4191; glibc's icmp6.h does not name it */
#endif

/* Route Information Option for prefix/64 via the RA sender (its link-local
 * source is the next hop): 16 bytes - length 2, so only the first 64 bits
 * of the prefix follow the 8-byte header. The preference byte carries the
 * medium preference in the kernel's route_pref bitfield position. */
static void rio(uint8_t *p, const char *prefix)
{
    struct in6_addr a;
    if (inet_pton(AF_INET6, prefix, &a) != 1) {
        fprintf(stderr, "bad RIO prefix %s\n", prefix);
        exit(1);
    }
    p[0] = ND_OPT_ROUTE_INFO;
    p[1] = 2;              /* 16 bytes */
    p[2] = 64;             /* prefix length */
    p[3] = 1 << 3;         /* medium route preference */
    put32(p + 4, 3600);    /* lifetime */
    memcpy(p + 8, &a, 8);  /* first 64 bits of the prefix */
}

int main(int argc, char **argv)
{
    if (argc < 3 || argc > 4) {
        fprintf(stderr, "usage: %s IFACE SRC_IPV6 [SECONDS]\n", argv[0]);
        return 2;
    }
    long seconds = argc == 4 ? atol(argv[3]) : 0;
    const char *ifname = argv[1];
    unsigned ifindex = if_nametoindex(ifname);
    if (!ifindex) { perror("if_nametoindex"); return 1; }

    struct in6_addr src;
    if (inet_pton(AF_INET6, argv[2], &src) != 1) {
        fprintf(stderr, "bad source %s\n", argv[2]);
        return 1;
    }

    int fd = socket(AF_INET6, SOCK_RAW, IPPROTO_ICMPV6);
    if (fd < 0) { perror("socket"); return 1; }

    struct ifreq ifr;
    memset(&ifr, 0, sizeof ifr);
    strncpy(ifr.ifr_name, ifname, IFNAMSIZ - 1);
    if (ioctl(fd, SIOCGIFHWADDR, &ifr) < 0) { perror("SIOCGIFHWADDR"); return 1; }
    const uint8_t *mac = (const uint8_t *)ifr.ifr_hwaddr.sa_data;

    uint8_t pkt[8 + 16 + 32 + 32 + 16];
    memset(pkt, 0, sizeof pkt);
    struct nd_router_advert *ra = (struct nd_router_advert *)pkt;
    ra->nd_ra_type = ND_ROUTER_ADVERT;
    ra->nd_ra_code = 0;
    ra->nd_ra_curhoplimit = 64;
    ra->nd_ra_flags_reserved = 0;
    ra->nd_ra_router_lifetime = htons(1800);
    ra->nd_ra_reachable = 0;
    ra->nd_ra_retransmit = 0;
    uint8_t *o = pkt + sizeof(*ra);
    o[0] = ND_OPT_SOURCE_LINKADDR;
    o[1] = 1;              /* 8 bytes */
    memcpy(o + 2, mac, 6);
    pio(o + 8, "fd00:1111::");
    pio(o + 8 + 32, "2001:db8:1::");
    rio(o + 8 + 32 + 32, "fd11:22::");

    struct in6_addr dst;
    inet_pton(AF_INET6, "ff02::1", &dst);

    /* ICMPv6 checksum over the pseudo-header (addresses, length, next
     * header folded in by hand). */
    uint32_t sum = 0;
    struct in6_addr *addrs[2] = { &src, &dst };
    for (int i = 0; i < 2; i++) {
        const uint16_t *p = (const uint16_t *)addrs[i];
        for (int k = 0; k < 8; k++)
            sum += ntohs(p[k]);
    }
    sum += (uint32_t)sizeof pkt + IPPROTO_ICMPV6;
    ra->nd_ra_cksum = cksum(pkt, sizeof pkt, sum);

    struct sockaddr_in6 sin;
    memset(&sin, 0, sizeof sin);
    sin.sin6_family = AF_INET6;
    sin.sin6_addr = dst;
    sin.sin6_scope_id = ifindex;

    fprintf(stderr, "ra_sender: %s src=%s mac=%02x:%02x:%02x:%02x:%02x:%02x for=%lds\n",
            ifname, argv[2], mac[0], mac[1], mac[2], mac[3], mac[4], mac[5], seconds);
    for (long sent = 0; seconds == 0 || sent < seconds * 10 / 7; sent++) {
        char cbuf[CMSG_SPACE(sizeof(int))];
        struct iovec iov = { pkt, sizeof pkt };
        struct msghdr msg;
        memset(&msg, 0, sizeof msg);
        msg.msg_name = &sin;
        msg.msg_namelen = sizeof sin;
        msg.msg_iov = &iov;
        msg.msg_iovlen = 1;
        msg.msg_control = cbuf;
        msg.msg_controllen = sizeof cbuf;
        struct cmsghdr *c = CMSG_FIRSTHDR(&msg);
        c->cmsg_level = IPPROTO_IPV6;
        c->cmsg_type = IPV6_HOPLIMIT;
        int hop = 255;
        c->cmsg_len = CMSG_LEN(sizeof hop);
        memcpy(CMSG_DATA(c), &hop, sizeof hop);
        if (sendmsg(fd, &msg, 0) < 0)
            perror("sendmsg");
        usleep(700000);
    }
    return 0;
}
