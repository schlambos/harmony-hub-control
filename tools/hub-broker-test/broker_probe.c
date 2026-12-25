/*
 * A probe over the broker client (webui/hub_broker.c), driven by
 * tools/hub-broker-test/test_hub_broker.py against a real codex_hubd built
 * from payload/source/codex_hubd.c and fake hal / engine servers.
 *
 *   broker_probe <op> <hub_id> <cmd> <data> <aux> <timeout_ms> <gap_ms> <flags> [press_ms]
 *
 * Prints:
 *   rc=<HUBD_*>
 *   len=<bytes of text>
 *   <the text>
 *
 * Nothing here is linked into a shipped binary.
 */

#include "hub_broker.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char text[262144];

int main(int argc, char **argv) {
    const char *op_name = argc > 1 ? argv[1] : "status";
    const char *hub_id = argc > 2 && argv[2][0] ? argv[2] : NULL;
    const char *cmd = argc > 3 && argv[3][0] ? argv[3] : NULL;
    const char *data = argc > 4 && argv[4][0] ? argv[4] : NULL;
    const char *aux = argc > 5 && argv[5][0] ? argv[5] : NULL;
    int timeout_ms = argc > 6 ? atoi(argv[6]) : 2000;
    int gap_ms = argc > 7 ? atoi(argv[7]) : 0;
    unsigned flags = argc > 8 ? (unsigned)strtoul(argv[8], NULL, 10) : 0;
    int press_ms = argc > 9 ? atoi(argv[9]) : 0;
    unsigned op;
    int rc;

    if (strcmp(op_name, "hbus") == 0) op = HUBD_OP_HBUS;
    else if (strcmp(op_name, "ltcp") == 0) op = HUBD_OP_LTCP;
    else if (strcmp(op_name, "seq") == 0) op = HUBD_OP_LTCP_SEQ;
    else op = HUBD_OP_STATUS;

    rc = hub_broker_call(op, flags, hub_id, cmd, data, aux, timeout_ms, gap_ms, press_ms,
                         text, sizeof(text));
    printf("rc=%d\nlen=%zu\n", rc, strlen(text));
    fwrite(text, 1, strlen(text), stdout);
    fputc('\n', stdout);
    return 0;
}
