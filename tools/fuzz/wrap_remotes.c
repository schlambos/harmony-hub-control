#include "routes_remotes.c"
#include "fuzz_wrappers.h"

int fuzz_remote_image_name_ok(const char *name) {
    return remote_image_name_ok(name);
}

int fuzz_png_dimensions(const unsigned char *d, size_t len, unsigned long *w, unsigned long *h) {
    return png_dimensions(d, len, w, h);
}
