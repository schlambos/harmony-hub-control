/* Wake-on-LAN for the hub's Wake on LAN devices (POST /api/wol/cmd).
   The send is codex_webos.c's send_wol, adapted to this process: build the
   102-byte magic packet (6x 0xFF + MAC x16) and send it on every usable
   interface's own broadcast address as well as 255.255.255.255. The
   per-interface send exists because with the cloud blocker on,
   255.255.255.255 can have no route, while the subnet broadcast always
   has its connected route. */
#include "wol.h"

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

static int wol_hex_nibble(unsigned char c) {
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	return -1;
}

int wol_parse_mac(const char *text, unsigned char out[6]) {
	const char *p, *end;
	size_t len;
	int sep = 0, i, all_zero = 1, all_ff = 1;
	if (!text || !out) return -1;
	p = text;
	while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
	end = p + strlen(p);
	while (end > p && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r' || end[-1] == '\n')) end--;
	len = (size_t)(end - p);
	if (len == 17) {
		sep = (unsigned char)p[2];
		if (sep != ':' && sep != '-') return -1;
	} else if (len != 12) {
		return -1;
	}
	for (i = 0; i < 6; i++) {
		int hi = wol_hex_nibble((unsigned char)p[0]);
		int lo = wol_hex_nibble((unsigned char)p[1]);
		if (hi < 0 || lo < 0) return -1;
		out[i] = (unsigned char)((hi << 4) | lo);
		if (out[i] != 0x00) all_zero = 0;
		if (out[i] != 0xFF) all_ff = 0;
		p += 2;
		if (sep && i < 5) {
			if (*p != sep) return -1;
			p++;
		}
	}
	if (p != end || all_zero || all_ff) return -1;
	return 0;
}

static int wol_sendto(int fd, const unsigned char *pkt, size_t len, struct in_addr dst) {
	struct sockaddr_in sa;
	memset(&sa, 0, sizeof sa);
	sa.sin_family = AF_INET;
	sa.sin_addr = dst;
	int sent = 0;
	for (int port = 7; port <= 9; port += 2) {
		sa.sin_port = htons((uint16_t)port);
		for (int k = 0; k < 2; k++)
			if (sendto(fd, pkt, len, 0, (struct sockaddr *)&sa, sizeof sa) == (ssize_t)len) sent = 1;
	}
	return sent;
}

static int wol_send_on(const char *ifname, const unsigned char *pkt, size_t len, struct in_addr dst) {
	int fd = socket(AF_INET, SOCK_DGRAM, 0);
	if (fd < 0) return 0;
	int one = 1;
	setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof one);
#ifdef SO_BINDTODEVICE
	setsockopt(fd, SOL_SOCKET, SO_BINDTODEVICE, ifname, (socklen_t)strlen(ifname) + 1);
#else
	(void)ifname;
#endif
	int sent = wol_sendto(fd, pkt, len, dst);
	close(fd);
	return sent;
}

int wol_send(const unsigned char mac[6]) {
	unsigned char pkt[102];
	memset(pkt, 0xff, 6);
	for (int i = 0; i < 16; i++)
		for (int j = 0; j < 6; j++)
			pkt[6 + i * 6 + j] = mac[j];
	int fd = socket(AF_INET, SOCK_DGRAM, 0);
	if (fd < 0) return 0;
	int one = 1;
	setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof one);
	char via[200] = "";
	size_t used = 0;
	struct ifaddrs *ifs = NULL;
	if (getifaddrs(&ifs) == 0) {
		for (struct ifaddrs *a = ifs; a; a = a->ifa_next) {
			if (!a->ifa_name || !a->ifa_addr || a->ifa_addr->sa_family != AF_INET || !a->ifa_broadaddr) continue;
			if (!(a->ifa_flags & IFF_UP) || !(a->ifa_flags & IFF_RUNNING) || !(a->ifa_flags & IFF_BROADCAST) ||
			    (a->ifa_flags & IFF_LOOPBACK)) continue;
			struct in_addr b = ((struct sockaddr_in *)a->ifa_broadaddr)->sin_addr;
			if (b.s_addr == htonl(INADDR_BROADCAST) || b.s_addr == 0) continue;
			if (wol_send_on(a->ifa_name, pkt, sizeof pkt, b) && used + 40 < sizeof via)
				used += (size_t)snprintf(via + used, sizeof via - used, "%s%s (%.15s)",
				                         used ? ", " : "", inet_ntoa(b), a->ifa_name);
		}
		freeifaddrs(ifs);
	}
	struct in_addr all = { htonl(INADDR_BROADCAST) };
	int global = wol_sendto(fd, pkt, sizeof pkt, all);
	int err = errno;
	close(fd);
	if (used || global) {
		fprintf(stderr, "codex_webui: sent Wake-on-LAN to %02X:%02X:%02X:%02X:%02X:%02X via %s%s%s\n",
		        mac[0], mac[1], mac[2], mac[3], mac[4], mac[5], via,
		        used && global ? ", " : "", global ? "255.255.255.255" : "");
		return 1;
	}
	fprintf(stderr, "codex_webui: Wake-on-LAN to %02X:%02X:%02X:%02X:%02X:%02X failed: %s\n",
	        mac[0], mac[1], mac[2], mac[3], mac[4], mac[5], strerror(err));
	return 0;
}
