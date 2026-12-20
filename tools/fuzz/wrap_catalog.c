#include "routes_catalog.c"
#include "fuzz_wrappers.h"

int fuzz_validate_protocol_object(const char *obj, const char *end, int *id_out, char *name_out, size_t name_len) {
    return validate_protocol_object(obj, end, id_out, name_out, name_len);
}

int fuzz_parse_catalog_import(const char *body, char *msg, size_t msglen) {
    char device_id[64];
    struct catalog_command *cmds = NULL;
    struct catalog_protocol *protos = NULL;
    int count = 0, pcount = 0, rc;
    rc = parse_catalog_import(body, device_id, sizeof(device_id),
                              &cmds, &count, &protos, &pcount, msg, msglen);
    free_catalog_commands(cmds, count);
    free_catalog_protocols(protos, pcount);
    return rc;
}
