/*
 * Host-side MPK validator for the CI gate (tools/plugins/validate_mpks.sh).
 *
 * This links the production install-time validation exactly as the shipped
 * plugin-service runs it: plugin_package_main's --inspect calls
 * read_package() in payload/source/plugins/package.c, which checks the
 * MPK1 framing, manifest_valid() (including plugin_id_valid() on every
 * command, input, state and settings ID) and the MIPS executable header.
 * --inspect itself needs root (plugin_package_main refuses other callers),
 * which CI cannot assume, so this harness includes package.c directly and
 * calls read_package() itself. The validation code is the production code,
 * unmodified; only the entry point differs. The remaining plugin-service
 * objects are dropped by --gc-sections/-dead_strip, so the link needs just
 * wire.c and semjson.c, the same objects the plugin-vault suite builds.
 */
#include "../../payload/source/plugins/package.c"

#include <stdio.h>

/* Defined by ingress.c in the real service; never set here. */
volatile sig_atomic_t plugin_stopping;

int main(int argc, char **argv)
{
    if (argc != 2) return 2;
    struct package p = {0};
    const char *error = read_package(argv[1], &p);
    size_t size = p.size;
    free(p.bytes);
    if (error) {
        printf("REJECTED %s: %s\n", argv[1], error);
        return 1;
    }
    printf("ok %s (%zu bytes)\n", argv[1], size);
    return 0;
}
