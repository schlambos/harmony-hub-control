#ifndef WEBUI_WOL_H
#define WEBUI_WOL_H

#include <stddef.h>

/* Parse AA:BB:CC:DD:EE:FF, AA-BB-CC-DD-EE-FF, or AABBCCDDEEFF (optional
   surrounding whitespace) into 6 bytes. Returns 0 on success, -1 for
   anything else, including all-zero and FF:FF:FF:FF:FF:FF. */
int wol_parse_mac(const char *text, unsigned char out[6]);

/* Send the 102-byte Wake-on-LAN magic packet for mac: to every up, running,
   broadcast-capable, non-loopback interface's own broadcast address (bound
   to that interface), and to 255.255.255.255, on ports 7 and 9, twice per
   port per destination. Returns 1 when any send succeeded, else 0. Optional
   out parameters report the interface list, whether 255.255.255.255 sent,
   the first errno on total failure, and a failure detail string. */
int wol_send(const unsigned char mac[6], char *via, size_t via_cap,
             int *out_global, int *out_err, char *err_detail, size_t err_detail_cap);

#endif /* WEBUI_WOL_H */
