#ifndef HUB_HTTP_PARSE_H
#define HUB_HTTP_PARSE_H

/*
 * Shared hex/URL/form parsing for the web UI and the recovery portal.
 * Caller buffers only, no global state.
 */

#include <stddef.h>

int hub_hex_nibble(int c);

/* In-place percent-decode; "+" becomes a space. */
void hub_url_decode_inplace(char *s);

/* Copy the named form field into out (URL-decoded), as both callers did.
   Returns 1 when found, 0 otherwise. */
int hub_form_value(const char *body, const char *name, char *out, size_t outlen);

/* The named parameter of a URL path's query (after '?'). */
int hub_query_value(const char *path, const char *name, char *out, size_t outlen);

#endif /* HUB_HTTP_PARSE_H */