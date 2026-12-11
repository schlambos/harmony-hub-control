#ifndef PLUGINS_BROKER_H
#define PLUGINS_BROKER_H

#include <stdint.h>

struct plugin_wol_limiter {
    uint64_t last_ms;
    unsigned tokens;
};

/** Generate 32 random bytes encoded as 64 lowercase hex chars + NUL. */
void plugin_entropy_hex(char out_hex[65]);

/** Parse a MAC address ("aa:bb:cc:dd:ee:ff" or '-') rejecting zero/broadcast/multicast. */
int plugin_parse_mac(const char *s, unsigned char mac[6]);

/** Format a 6-byte MAC address as lowercase colon-separated string. */
void plugin_format_mac(const unsigned char mac[6], char out[18]);

/** Look up `ip` in /proc/net/arp (or MELODIOUS_PROC_NET_ARP in tests). Returns 0 if found. */
int plugin_arp_lookup(const char *ip, char mac_out[18]);

/** Send rate-limited WoL magic packets on all active broadcast interfaces. Returns >=0 sent count, -EAGAIN on limit, -errno on error. */
int plugin_wol_send(struct plugin_wol_limiter *lim, uint64_t now_ms, const unsigned char mac[6]);

#endif
