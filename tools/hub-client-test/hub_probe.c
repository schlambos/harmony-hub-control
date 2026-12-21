/*
 * A probe over the shared hub clients (webui/hub_ltcp.c, webui/hub_hbus.c),
 * driven by tools/hub-client-test/test_hub_clients.py against fake servers.
 * It prints one line the test asserts on:
 *
 *   rc=<code> wrote=<0|1> resp=<text>
 *
 * Nothing here is linked into a shipped binary.
 */

#include "hub_hbus.h"
#include "hub_ltcp.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char response[HUB_LTCP_MAX_RESPONSE_SIZE];
static char reply[65536];

int main(int argc, char **argv) {
    const char *mode = argc > 1 ? argv[1] : "";
    long long deadline_ms = 0;

    if (strcmp(mode, "ltcp") == 0 && argc >= 5) {
        /* ltcp <cmd> <data> <timeout> [payload_hex] [bin_hex] [deadline_ms] */
        const char *cmd = argv[2];
        const char *data = argv[3];
        int timeout = atoi(argv[4]);
        const char *hex = argc > 5 && argv[5][0] ? argv[5] : NULL;
        int bin_hex = argc > 6 ? atoi(argv[6]) : 0;
        struct hub_ltcp_conn conn;
        int rc;
        if (argc > 7) deadline_ms = hub_ltcp_now_ms() + atoll(argv[7]);
        if (hub_ltcp_open(&conn, hub_ltcp_wait_seconds(cmd, timeout)) != 0) {
            printf("rc=%d\nwrote=0\nresp=\n", HUB_LTCP_CONNECT_FAILED);
            return 0;
        }
        rc = hub_ltcp_call(&conn, cmd, data, timeout, hex, response, sizeof(response),
                           bin_hex, deadline_ms);
        printf("rc=%d\nwrote=%d\nresp=%s\n", rc, conn.wrote, response);
        hub_ltcp_close(&conn);
        return 0;
    }

    if (strcmp(mode, "ltcp-seq") == 0 && argc >= 8) {
        /* ltcp-seq <cmd> <data> <timeout> <gap_ms> <one_connection> <text> [deadline_ms] [press_ms] */
        const char *cmd = argv[2];
        const char *data = argv[3];
        int timeout = atoi(argv[4]);
        int gap_ms = atoi(argv[5]);
        int one_connection = atoi(argv[6]);
        const char *text = argv[7];
        int sent = 0;
        int rc;
        int press_ms = argc > 9 ? atoi(argv[9]) : 5;
        if (argc > 8) deadline_ms = hub_ltcp_now_ms() + atoll(argv[8]);
        rc = hub_ltcp_sequence(cmd, data, timeout, text, gap_ms, press_ms, response,
                               sizeof(response), &sent, one_connection, deadline_ms);
        printf("rc=%d\nsent=%d\nresp=%s\n", rc, sent, response);
        return 0;
    }

    if (strcmp(mode, "hbus") == 0 && argc >= 5) {
        /* hbus <hub_id> <cmd> <params> [deadline_ms] */
        const char *hub_id = argv[2];
        const char *cmd = argv[3];
        const char *params = argv[4];
        struct hub_hbus_conn conn;
        char request_id[96];
        char payload[16384];
        int rc;
        if (argc > 5) deadline_ms = hub_hbus_now_ms() + atoll(argv[5]);
        hub_hbus_make_request_id(request_id, sizeof(request_id));
        if (hub_hbus_build_payload(payload, sizeof(payload), hub_id, cmd, params,
                request_id) != 0) {
            printf("rc=%d\nwrote=0\nid=%s\nreply=\n", HUB_HBUS_NOT_SENT, request_id);
            return 0;
        }
        if (hub_hbus_open(&conn, hub_id) != 0) {
            printf("rc=%d\nwrote=0\nid=%s\nreply=\n", HUB_HBUS_NOT_SENT, request_id);
            return 0;
        }
        if (hub_hbus_send_text(&conn, payload) != 0) {
            rc = conn.wrote ? HUB_HBUS_UNKNOWN : HUB_HBUS_NOT_SENT;
            printf("rc=%d\nwrote=%d\nid=%s\nreply=\n", rc, conn.wrote, request_id);
            hub_hbus_close(&conn);
            return 0;
        }
        rc = hub_hbus_recv_reply(&conn, request_id, reply, sizeof(reply), deadline_ms);
        printf("rc=%d\nwrote=%d\nid=%s\nreply=%s\n", rc, conn.wrote, request_id, reply);
        hub_hbus_close(&conn);
        return 0;
    }

    fprintf(stderr, "usage: %s ltcp|ltcp-seq|hbus ...\n", argv[0]);
    return 2;
}
