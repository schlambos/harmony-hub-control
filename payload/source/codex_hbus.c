/*
 * codex_hbus: one HBus call to the local Harmony engine.
 *
 * The client itself lives in webui/hub_hbus.c, which codex_webui links too, so
 * there is one implementation of the wire protocol (Phase A of
 * REVIEW_PERSISTENT_HUB_CONNECTIONS.md).  This file is only the command line.
 */

#include "hub_hbus.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static char *read_params_file(const char *path) {
    FILE *f;
    struct stat st;
    char *data;
    size_t got;
    if (!path || !path[0] || stat(path, &st) != 0 ||
        st.st_size < 0 || st.st_size > HUB_HBUS_MAX_PARAMS_BYTES) {
        return NULL;
    }
    f = fopen(path, "rb");
    if (!f) return NULL;
    data = (char *)malloc((size_t)st.st_size + 1);
    if (!data) {
        fclose(f);
        return NULL;
    }
    got = fread(data, 1, (size_t)st.st_size, f);
    fclose(f);
    if (got != (size_t)st.st_size) {
        free(data);
        return NULL;
    }
    data[got] = 0;
    return data;
}

int main(int argc, char **argv) {
    const char *hub_id;
    const char *cmd;
    const char *params;
    char *params_owned = NULL;
    char *payload;
    char request_id[96];
    size_t payload_len;
    struct hub_hbus_conn conn;
    int rc = 1;
    if (argc < 3) {
        fprintf(stderr, "usage: %s <hub_id> <cmd> [params-json|@params-file]\n", argv[0]);
        return 2;
    }
    hub_id = argv[1];
    cmd = argv[2];
    if (argc > 3 && argv[3][0] == '@' && argv[3][1]) {
        params_owned = read_params_file(argv[3] + 1);
        if (!params_owned) {
            fprintf(stderr, "unable to read params file\n");
            return 2;
        }
        params = params_owned;
    } else {
        params = argc > 3 ? argv[3] : "{}";
    }
    hub_hbus_make_request_id(request_id, sizeof(request_id));
    payload_len = strlen(hub_id) + strlen(cmd) + strlen(params) +
        strlen(request_id) + 256;
    payload = (char *)malloc(payload_len);
    if (!payload) {
        free(params_owned);
        return 1;
    }
    hub_hbus_build_payload(payload, payload_len, hub_id, cmd, params, request_id);
    if (hub_hbus_open(&conn, hub_id) == -1) {
        perror("connect");
        goto out;
    }
    if (conn.fd < 0) {
        goto out;
    }
    if (hub_hbus_send_text(&conn, payload) != 0) {
        perror("send");
        goto close_out;
    }
    if (hub_hbus_recv_reply(&conn, request_id, NULL, 0, 0) == HUB_HBUS_OK) {
        rc = 0;
    }
close_out:
    hub_hbus_close(&conn);
out:
    free(payload);
    free(params_owned);
    return rc;
}
