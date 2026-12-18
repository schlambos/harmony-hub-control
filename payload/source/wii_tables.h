#ifndef MELODIOUS_WII_TABLES_H
#define MELODIOUS_WII_TABLES_H

#include <stddef.h>

struct wii_request_response {
    const char *request;
    unsigned short request_size;
    const char *response;
    unsigned short response_size;
};

extern const struct wii_request_response wii_sdp_requests[];
extern const size_t wii_sdp_request_count;
extern const struct wii_request_response wii_hid_requests[];
extern const size_t wii_hid_request_count;

#endif
