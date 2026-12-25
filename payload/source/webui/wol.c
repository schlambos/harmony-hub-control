/* Shared Wake-on-LAN sender compiled into codex_webui, codex_webos, and
   codex_androidtv: build the 102-byte magic packet (6x 0xFF + MAC x16) and
   send it on every usable interface's own broadcast address (bound to that
   interface) as well as 255.255.255.255, on ports 7 and 9, twice each. */
#include "wol.h"

#include <arpa/inet.h>
#include <errno.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <stdio.h>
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

static int wol_sendto(int fd, const unsigned char *pkt, size_t len, struct in_addr dst, int *first_err) {
	struct sockaddr_in sa;
	memset(&sa, 0, sizeof sa);
	sa.sin_family = AF_INET;
	sa.sin_addr = dst;
	int sent = 0;
	for (int port = 7; port <= 9; port += 2) {
		sa.sin_port = htons((uint16_t)port);
		for (int k = 0; k < 2; k++) {
			if (sendto(fd, pkt, len, 0, (struct sockaddr *)&sa, sizeof sa) == (ssize_t)len)
				sent = 1;
			else if (first_err && !*first_err && errno)
				*first_err = errno;
		}
	}
	return sent;
}

static int wol_send_on(const char *ifname, const unsigned char *pkt, size_t len,
                       struct in_addr dst, int *out_err, int *out_is_socket) {
	int fd = socket(AF_INET, SOCK_DGRAM, 0);
	if (fd < 0) {
		if (out_err) *out_err = errno;
		if (out_is_socket) *out_is_socket = 1;
		return 0;
	}
	int one = 1;
	setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof one);
#ifdef SO_BINDTODEVICE
	setsockopt(fd, SOL_SOCKET, SO_BINDTODEVICE, ifname, (socklen_t)strlen(ifname) + 1);
#else
	(void)ifname;
#endif
	int err = 0;
	int sent = wol_sendto(fd, pkt, len, dst, &err);
	close(fd);
	if (!sent && out_err) *out_err = err;
	return sent;
}

int wol_send(const unsigned char mac[6], char *via, size_t via_cap,
             int *out_global, int *out_err, char *err_detail, size_t err_detail_cap) {
	unsigned char pkt[102];
	memset(pkt, 0xff, 6);
	for (int i = 0; i < 16; i++)
		for (int j = 0; j < 6; j++)
			pkt[6 + i * 6 + j] = mac[j];
	if (via && via_cap) via[0] = 0;
	if (out_global) *out_global = 0;
	if (out_err) *out_err = 0;
	if (err_detail && err_detail_cap) err_detail[0] = 0;
	int fd = socket(AF_INET, SOCK_DGRAM, 0);
	if (fd < 0) {
		int e = errno;
		if (out_err) *out_err = e;
		if (err_detail && err_detail_cap)
			snprintf(err_detail, err_detail_cap, "socket: %s", strerror(e));
		return 0;
	}
	int one = 1;
	setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof one);
	size_t used = 0;
	int any_iface = 0, ifaddrs_err = 0, if_err = 0, if_err_socket = 0;
	char if_err_name[16] = "";
	struct ifaddrs *ifs = NULL;
	if (getifaddrs(&ifs) == 0) {
		for (struct ifaddrs *a = ifs; a; a = a->ifa_next) {
			if (!a->ifa_name || !a->ifa_addr || a->ifa_addr->sa_family != AF_INET || !a->ifa_broadaddr) continue;
			if (!(a->ifa_flags & IFF_UP) || !(a->ifa_flags & IFF_RUNNING) || !(a->ifa_flags & IFF_BROADCAST) ||
			    (a->ifa_flags & IFF_LOOPBACK)) continue;
			struct in_addr b = ((struct sockaddr_in *)a->ifa_broadaddr)->sin_addr;
			if (b.s_addr == htonl(INADDR_BROADCAST) || b.s_addr == 0) continue;
			int e = 0, is_sock = 0;
			if (wol_send_on(a->ifa_name, pkt, sizeof pkt, b, &e, &is_sock)) {
				any_iface = 1;
				if (via && used + 40 < via_cap)
					used += (size_t)snprintf(via + used, via_cap - used, "%s%s (%.15s)",
					                         used ? ", " : "", inet_ntoa(b), a->ifa_name);
			} else if (!if_err && e) {
				if_err = e;
				if_err_socket = is_sock;
				snprintf(if_err_name, sizeof if_err_name, "%s", a->ifa_name);
			}
		}
		freeifaddrs(ifs);
	} else {
		ifaddrs_err = errno;
	}
	struct in_addr all = { htonl(INADDR_BROADCAST) };
	int global_err = 0;
	int global = wol_sendto(fd, pkt, sizeof pkt, all, &global_err);
	close(fd);
	if (out_global) *out_global = global;
	if (any_iface || global) return 1;
	int err = if_err ? if_err : (global_err ? global_err : ifaddrs_err);
	if (out_err) *out_err = err;
	if (err_detail && err_detail_cap) {
		size_t dused = 0;
		if (ifaddrs_err)
			dused += (size_t)snprintf(err_detail + dused, err_detail_cap - dused,
			                          "getifaddrs: %s", strerror(ifaddrs_err));
		if (if_err && dused < err_detail_cap)
			dused += (size_t)snprintf(err_detail + dused, err_detail_cap - dused,
			                          "%s%s%s: %s", dused ? "; " : "", if_err_name,
			                          if_err_socket ? " socket" : "", strerror(if_err));
		if (global_err && dused < err_detail_cap)
			snprintf(err_detail + dused, err_detail_cap - dused,
			         "%s255.255.255.255: %s", dused ? "; " : "", strerror(global_err));
	}
	return 0;
}
