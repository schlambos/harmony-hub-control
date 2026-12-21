/* Unit tests for codex_webui's Wake-on-LAN sender (payload/source/webui/wol.c):
 * MAC validation and the magic packet, on the shape of tools/webos/wol_test.c.
 *
 * Includes wol.c with network syscalls replaced by fakes, so zero packets
 * ever hit the real network.
 *
 * Run via: sh tools/wol/wol_test.sh
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

struct fake_if {
	const char *name;
	int family;
	const char *addr;
	const char *brd;
	unsigned flags;
};

#define MAX_FAKE_IFS 8
#define MAX_SENT 64

static struct fake_if fake_ifs[MAX_FAKE_IFS];
static int fake_nifs;
static int fail_global_broadcast;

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
#define FAKE_FD_BASE 500

static int fake_socket(int dom, int type, int proto) {
	(void)dom; (void)type; (void)proto;
	for (int i = 0; i < 32; i++) {
		if (!socks[i].open) {
			memset(&socks[i], 0, sizeof socks[i]);
			socks[i].open = 1;
			return FAKE_FD_BASE + i;
		}
	}
	errno = EMFILE;
	return -1;
}

static int fake_close(int fd) {
	if (fd >= FAKE_FD_BASE && fd < FAKE_FD_BASE + 32) {
		socks[fd - FAKE_FD_BASE].open = 0;
		return 0;
	}
	return close(fd);
}

static int fake_setsockopt(int fd, int level, int opt, const void *val, socklen_t len) {
	if (fd < FAKE_FD_BASE || fd >= FAKE_FD_BASE + 32) return 0;
	struct fake_sock *s = &socks[fd - FAKE_FD_BASE];
	if (level == SOL_SOCKET && opt == SO_BROADCAST && len >= (socklen_t)sizeof(int)) {
		s->broadcast = *(const int *)val;
	}
#ifdef SO_BINDTODEVICE
	if (level == SOL_SOCKET && opt == SO_BINDTODEVICE && val && len > 0) {
		snprintf(s->dev, sizeof s->dev, "%.*s", (int)len, (const char *)val);
	}
#endif
	return 0;
}

static ssize_t fake_sendto(int fd, const void *buf, size_t len, int flags,
                           const struct sockaddr *addr, socklen_t alen) {
	(void)flags; (void)alen;
	if (fd < FAKE_FD_BASE || fd >= FAKE_FD_BASE + 32) { errno = EBADF; return -1; }
	struct fake_sock *s = &socks[fd - FAKE_FD_BASE];
	const struct sockaddr_in *sa = (const struct sockaddr_in *)addr;
	char dst[INET_ADDRSTRLEN] = "";
	inet_ntop(AF_INET, &sa->sin_addr, dst, sizeof dst);
	int fail = fail_global_broadcast && !strcmp(dst, "255.255.255.255");
	if (nsent < MAX_SENT) {
		struct sent_pkt *p = &sent[nsent++];
		memset(p, 0, sizeof *p);
		snprintf(p->dev, sizeof p->dev, "%s", s->dev);
		p->broadcast = s->broadcast;
		snprintf(p->dst, sizeof p->dst, "%s", dst);
		p->port = ntohs(sa->sin_port);
		p->len = len;
		if (len <= sizeof p->data) memcpy(p->data, buf, len);
		p->ok = !fail;
	}
	if (fail) { errno = ENETUNREACH; return -1; }
	return (ssize_t)len;
}

static int fake_getifaddrs(struct ifaddrs **out) {
	struct ifaddrs *head = NULL, **tail = &head;
	for (int i = 0; i < fake_nifs; i++) {
		struct ifaddrs *a = calloc(1, sizeof *a);
		a->ifa_name = strdup(fake_ifs[i].name);
		a->ifa_flags = fake_ifs[i].flags;
		if (fake_ifs[i].addr) {
			struct sockaddr_in *sa = calloc(1, sizeof *sa);
			sa->sin_family = (sa_family_t)fake_ifs[i].family;
			inet_pton(AF_INET, fake_ifs[i].addr, &sa->sin_addr);
			a->ifa_addr = (struct sockaddr *)sa;
		}
		if (fake_ifs[i].brd) {
			struct sockaddr_in *ba = calloc(1, sizeof *ba);
			ba->sin_family = (sa_family_t)fake_ifs[i].family;
			inet_pton(AF_INET, fake_ifs[i].brd, &ba->sin_addr);
			a->ifa_broadaddr = (struct sockaddr *)ba;
		}
		*tail = a;
		tail = &a->ifa_next;
	}
	*out = head;
	return 0;
}

static void fake_freeifaddrs(struct ifaddrs *a) {
	while (a) {
		struct ifaddrs *n = a->ifa_next;
		free(a->ifa_name);
		free(a->ifa_addr);
		free(a->ifa_broadaddr);
		free(a);
		a = n;
	}
}

#define socket fake_socket
#define close fake_close
#define setsockopt fake_setsockopt
#define sendto fake_sendto
#define getifaddrs fake_getifaddrs
#define freeifaddrs fake_freeifaddrs
#include "../../payload/source/webui/wol.c"
#undef socket
#undef close
#undef setsockopt
#undef sendto
#undef getifaddrs
#undef freeifaddrs

static int fails;
#define CHECK(cond, msg) do { \
	if (!(cond)) { fprintf(stderr, "FAIL: %s\n", msg); fails++; } \
	else { printf("ok: %s\n", msg); } \
} while (0)

static int is_magic_packet(const unsigned char *buf, size_t len, const unsigned char mac[6]) {
	if (len != 102) return 0;
	for (int i = 0; i < 6; i++) if (buf[i] != 0xff) return 0;
	for (int i = 0; i < 16; i++)
		if (memcmp(buf + 6 + i * 6, mac, 6) != 0) return 0;
	return 1;
}

int main(void) {
	/* 1. MAC parsing & validation */
	unsigned char mac[6];
	const unsigned char want[6] = { 0xAA, 0xBB, 0xCC, 0x11, 0x22, 0x33 };
	CHECK(wol_parse_mac("aa:bb:cc:11:22:33", mac) == 0 && !memcmp(mac, want, 6), "colon MAC");
	CHECK(wol_parse_mac("AA-BB-CC-11-22-33", mac) == 0 && !memcmp(mac, want, 6), "dash MAC");
	CHECK(wol_parse_mac("aabbcc112233", mac) == 0 && !memcmp(mac, want, 6), "bare hex MAC");
	CHECK(wol_parse_mac(" AA:BB:CC:11:22:33 ", mac) == 0 && !memcmp(mac, want, 6), "padded MAC");
	CHECK(wol_parse_mac("", mac) != 0, "empty MAC rejected");
	CHECK(wol_parse_mac("00:00:00:00:00:00", mac) != 0, "all-zero MAC rejected");
	CHECK(wol_parse_mac("FF:FF:FF:FF:FF:FF", mac) != 0, "broadcast MAC rejected");
	CHECK(wol_parse_mac("AA:BB-CC:11:22:33", mac) != 0, "mixed separators rejected");
	CHECK(wol_parse_mac("GG:BB:CC:11:22:33", mac) != 0, "non-hex MAC rejected");
	CHECK(wol_parse_mac("AA:BB:CC:11:22", mac) != 0, "short MAC rejected");
	CHECK(wol_parse_mac(NULL, mac) != 0, "NULL MAC rejected");

	/* 2. Subnet broadcast with cloud blocker (ENETUNREACH on 255.255.255.255) */
	fake_nifs = 3;
	fake_ifs[0] = (struct fake_if){ "lo", AF_INET, "127.0.0.1", "127.255.255.255", IFF_UP | IFF_RUNNING | IFF_LOOPBACK };
	fake_ifs[1] = (struct fake_if){ "eth0", AF_INET, "192.168.1.10", "192.168.1.255", IFF_UP | IFF_RUNNING | IFF_BROADCAST };
	fake_ifs[2] = (struct fake_if){ "wlan0", AF_INET, "192.168.1.11", "192.168.1.255", IFF_UP | IFF_BROADCAST }; /* not running */
	fail_global_broadcast = 1;
	nsent = 0;

	CHECK(wol_parse_mac("AA:BB:CC:11:22:33", mac) == 0, "parse target MAC");
	CHECK(wol_send(mac) == 1, "wol_send succeeds via subnet broadcast when default route is absent");
	int subnet_ok = 0, loopback_seen = 0, down_seen = 0;
	for (int i = 0; i < nsent; i++) {
		if (!strcmp(sent[i].dst, "192.168.1.255") && sent[i].ok) {
			CHECK(sent[i].broadcast == 1, "SO_BROADCAST set on subnet packet");
			CHECK(is_magic_packet(sent[i].data, sent[i].len, want), "valid 102-byte magic packet");
			subnet_ok++;
		}
		if (!strcmp(sent[i].dst, "127.255.255.255")) loopback_seen = 1;
		if (!strcmp(sent[i].dev, "wlan0")) down_seen = 1;
	}
	CHECK(subnet_ok == 4, "sent 4 subnet broadcast packets (ports 7 & 9 x2)");
	CHECK(!loopback_seen, "skipped loopback interface");
	CHECK(!down_seen, "skipped non-running wlan0 interface");

	/* 3. No usable interface and no global route: the send reports failure */
	fake_nifs = 1;
	fake_ifs[0] = (struct fake_if){ "lo", AF_INET, "127.0.0.1", "127.255.255.255", IFF_UP | IFF_RUNNING | IFF_LOOPBACK };
	fail_global_broadcast = 1;
	nsent = 0;
	CHECK(wol_send(mac) == 0, "wol_send reports failure when nothing can be sent");

	if (fails) {
		fprintf(stderr, "wol_test: %d failure(s)\n", fails);
		return 1;
	}
	printf("wol_test: ALL CHECKS PASSED\n");
	return 0;
}
