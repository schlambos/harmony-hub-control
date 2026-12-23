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
#include <signal.h>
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
static int fail_if_errno;
static int fail_global_errno;
static int fail_socket_errno;
static int fail_socket_on_call;
static int socket_calls;
static int fail_getifaddrs_errno;
static int fail_bind_errno;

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
	socket_calls++;
	if (fail_socket_errno && (!fail_socket_on_call || socket_calls == fail_socket_on_call)) {
		errno = fail_socket_errno;
		return -1;
	}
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
		if (fail_bind_errno) { errno = fail_bind_errno; return -1; }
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
	int is_global = !strcmp(dst, "255.255.255.255");
	int send_err = 0;
	if (is_global && fail_global_errno) send_err = fail_global_errno;
	else if (is_global && fail_global_broadcast) send_err = ENETUNREACH;
	else if (!is_global && fail_if_errno) send_err = fail_if_errno;
	if (nsent < MAX_SENT) {
		struct sent_pkt *p = &sent[nsent++];
		memset(p, 0, sizeof *p);
		snprintf(p->dev, sizeof p->dev, "%s", s->dev);
		p->broadcast = s->broadcast;
		snprintf(p->dst, sizeof p->dst, "%s", dst);
		p->port = ntohs(sa->sin_port);
		p->len = len;
		if (len <= sizeof p->data) memcpy(p->data, buf, len);
		p->ok = !send_err;
	}
	if (send_err) { errno = send_err; return -1; }
	return (ssize_t)len;
}

static int fake_getifaddrs(struct ifaddrs **out) {
	if (fail_getifaddrs_errno) { errno = fail_getifaddrs_errno; return -1; }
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

#define main codex_webui_main
#define socket fake_socket
#define close fake_close
#define setsockopt fake_setsockopt
#define sendto fake_sendto
#define getifaddrs fake_getifaddrs
#define freeifaddrs fake_freeifaddrs
#include "../webui_test_unity.c"
#undef socket
#undef close
#undef setsockopt
#undef sendto
#undef getifaddrs
#undef freeifaddrs
#undef main

static int post_wol_cmd(const char *body, char *errbuf, size_t errcap) {
	int sv[2], p[2], saved, code = 0;
	char req[1024], resp[1024];
	if (pipe(p) != 0) return -1;
	fflush(stderr);
	saved = dup(STDERR_FILENO);
	dup2(p[1], STDERR_FILENO);
	close(p[1]);
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) {
		dup2(saved, STDERR_FILENO);
		close(saved);
		close(p[0]);
		return -1;
	}
	snprintf(req, sizeof req,
		"POST /api/wol/cmd HTTP/1.1\r\nHost: 127.0.0.1:8080\r\nContent-Type: application/json\r\n"
		"Content-Length: %zu\r\n\r\n%s", strlen(body), body);
	write(sv[1], req, strlen(req));
	shutdown(sv[1], SHUT_WR);
	handle_client(sv[0]);
	close(sv[0]);
	ssize_t n = read(sv[1], resp, sizeof resp - 1);
	close(sv[1]);
	resp[n > 0 ? n : 0] = 0;
	sscanf(resp, "HTTP/1.%*d %d", &code);
	fflush(stderr);
	dup2(saved, STDERR_FILENO);
	close(saved);
	ssize_t en = read(p[0], errbuf, errcap - 1);
	close(p[0]);
	errbuf[en > 0 ? en : 0] = 0;
	return code;
}

static void reset_fakes(void) {
	memset(socks, 0, sizeof socks);
	fail_global_broadcast = fail_if_errno = fail_global_errno = 0;
	fail_socket_errno = fail_socket_on_call = socket_calls = 0;
	fail_getifaddrs_errno = fail_bind_errno = nsent = 0;
}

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
	char via[200], detail[192], log[512];
	int global = 0, err = 0;
	CHECK(wol_send(mac, via, sizeof via, &global, &err, detail, sizeof detail) == 1,
	      "wol_send succeeds via subnet broadcast when default route is absent");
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
	CHECK(global == 0 && strstr(via, "192.168.1.255 (eth0)") != NULL, "via reports subnet broadcast only");

	/* 3. No usable interface and no global route: the send reports failure */
	reset_fakes();
	fake_nifs = 1;
	fake_ifs[0] = (struct fake_if){ "lo", AF_INET, "127.0.0.1", "127.255.255.255", IFF_UP | IFF_RUNNING | IFF_LOOPBACK };
	fail_global_broadcast = 1;
	CHECK(wol_send(mac, via, sizeof via, &global, &err, detail, sizeof detail) == 0,
	      "wol_send reports failure when nothing can be sent");
	CHECK(err == ENETUNREACH && strstr(detail, "255.255.255.255: ") != NULL,
	      "reports global broadcast errno and detail");

	/* 4. SO_BINDTODEVICE failure still sends unbound on subnet */
	reset_fakes();
	fake_nifs = 1;
	fake_ifs[0] = (struct fake_if){ "eth0", AF_INET, "192.168.1.10", "192.168.1.255", IFF_UP | IFF_RUNNING | IFF_BROADCAST };
	fail_bind_errno = EPERM;
	fail_global_broadcast = 1;
	CHECK(wol_send(mac, via, sizeof via, &global, &err, detail, sizeof detail) == 1 && nsent >= 4 && sent[0].dev[0] == 0,
	      "SO_BINDTODEVICE EPERM falls back to unbound subnet broadcast");

	/* 5. socket() failure, per-interface socket() failure, subnet+global failures, and getifaddrs() failure */
	reset_fakes();
	fake_nifs = 1;
	fake_ifs[0] = (struct fake_if){ "eth0", AF_INET, "192.168.1.10", "192.168.1.255", IFF_UP | IFF_RUNNING | IFF_BROADCAST };
	fail_socket_errno = EMFILE;
	CHECK(wol_send(mac, via, sizeof via, &global, &err, detail, sizeof detail) == 0 &&
	      err == EMFILE && strstr(detail, "socket: ") != NULL && strstr(detail, strerror(EMFILE)) != NULL,
	      "main socket() failure reports errno and socket detail");

	reset_fakes();
	fail_socket_errno = EMFILE;
	fail_socket_on_call = 2; /* per-interface socket() */
	fail_global_errno = ENETUNREACH;
	CHECK(wol_send(mac, via, sizeof via, &global, &err, detail, sizeof detail) == 0 &&
	      err == EMFILE && strstr(detail, "eth0 socket: ") != NULL && strstr(detail, "255.255.255.255: ") != NULL,
	      "per-interface socket() failure is preserved ahead of global ENETUNREACH");

	reset_fakes();
	fail_if_errno = ENETDOWN;
	fail_global_errno = ENETUNREACH;
	CHECK(wol_send(mac, via, sizeof via, &global, &err, detail, sizeof detail) == 0 &&
	      err == ENETDOWN && strstr(detail, "eth0: ") != NULL && strstr(detail, strerror(ENETDOWN)) != NULL &&
	      strstr(detail, "255.255.255.255: ") != NULL && strstr(detail, strerror(ENETUNREACH)) != NULL,
	      "subnet ENETDOWN is not masked by final global ENETUNREACH");

	reset_fakes();
	fail_getifaddrs_errno = ENOMEM;
	fail_global_errno = ENETUNREACH;
	CHECK(wol_send(mac, via, sizeof via, &global, &err, detail, sizeof detail) == 0 &&
	      strstr(detail, "getifaddrs: ") != NULL && strstr(detail, "255.255.255.255: ") != NULL,
	      "getifaddrs() failure is recorded alongside global failure");

	/* 6. POST /api/wol/cmd HTTP status and stderr logging */
	signal(SIGPIPE, SIG_IGN);
	reset_fakes();
	CHECK(post_wol_cmd("", log, sizeof log) == 400 &&
	      strstr(log, "request refused (device -): request body is required") != NULL,
	      "empty /api/wol/cmd 400 logged");
	CHECK(post_wol_cmd("{\"device\":\"wol1234\",\"command\":\"Sleep\",\"mac\":\"AA:BB:CC:11:22:33\"}", log, sizeof log) == 400 &&
	      strstr(log, "request refused (device wol1234, command Sleep): unsupported command") != NULL,
	      "unsupported command 400 logged with device id");
	CHECK(post_wol_cmd("{\"device\":\"wol1234\",\"command\":\"Wake\",\"mac\":\"bad\"}", log, sizeof log) == 400 &&
	      strstr(log, "request refused (device wol1234, command Wake): invalid MAC address") != NULL,
	      "invalid MAC 400 logged with device id");
	reset_fakes();
	fail_socket_errno = EMFILE;
	CHECK(post_wol_cmd("{\"device\":\"wol1234\",\"command\":\"Wake\",\"mac\":\"AA:BB:CC:11:22:33\"}", log, sizeof log) == 500 &&
	      strstr(log, "device wol1234 command Wake") != NULL && strstr(log, "failed: socket: ") != NULL,
	      "500 socket() failure logged with device, command and socket error");
	reset_fakes();
	fail_if_errno = ENETDOWN;
	fail_global_errno = ENETUNREACH;
	CHECK(post_wol_cmd("{\"device\":\"wol1234\",\"command\":\"Wake\",\"mac\":\"AA:BB:CC:11:22:33\"}", log, sizeof log) == 500 &&
	      strstr(log, "device wol1234 command Wake") != NULL && strstr(log, "eth0: ") != NULL &&
	      strstr(log, strerror(ENETDOWN)) != NULL && strstr(log, "255.255.255.255: ") != NULL,
	      "500 send failure logs device, command, subnet error and global error");
	reset_fakes();
	fail_global_errno = ENETUNREACH;
	CHECK(post_wol_cmd("{\"device\":\"wol1234\",\"command\":\"Wake\",\"mac\":\"AA:BB:CC:11:22:33\"}", log, sizeof log) == 200 &&
	      strstr(log, "sent Wake-on-LAN for device wol1234 command Wake") != NULL &&
	      strstr(log, "192.168.1.255 (eth0)") != NULL,
	      "200 send logs device, command and subnet path");

	if (fails) {
		fprintf(stderr, "wol_test: %d failure(s)\n", fails);
		return 1;
	}
	printf("wol_test: ALL CHECKS PASSED\n");
	return 0;
}
