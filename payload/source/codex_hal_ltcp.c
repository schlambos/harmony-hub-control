/*
 * codex_hal_ltcp: LTCP calls to the hub's own hal.
 *
 * The client itself lives in webui/hub_ltcp.c, which codex_webui links too, so
 * there is one implementation of the wire protocol (Phase A of
 * REVIEW_PERSISTENT_HUB_CONNECTIONS.md).  This file is only the command line,
 * and it keeps the exit codes and output it always had.
 */

#include "hub_ltcp.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* The exit codes codex_hal_ltcp has always used:
   0 sent and answered, 1 connect/send/too large, 2 no usable reply or an
   invalid hex payload, 3 a bthid.report refused for want of a HID link. */
static int helper_exit_code(int rc) {
    switch (rc) {
    case HUB_LTCP_OK:
        return 0;
    case HUB_LTCP_REFUSED:
        return 3;
    case HUB_LTCP_BAD_REPLY:
    case HUB_LTCP_TIMED_OUT:
    case HUB_LTCP_UNKNOWN:
        return 2;
    default:
        return 1;
    }
}

static char *read_sequence_file(const char *path) {
    FILE *f;
    struct stat st;
    char *data;
    size_t got;
    if (!path || !path[0] || stat(path, &st) != 0 || st.st_size < 0) return NULL;
    f = fopen(path, "rb");
    if (!f) return NULL;
    data = (char *)malloc((size_t)st.st_size + 1);
    if (!data) {
        fclose(f);
        return NULL;
    }
    got = fread(data, 1, (size_t)st.st_size, f);
    fclose(f);
    data[got] = 0;
    return data;
}

int main(int argc, char **argv) {
    const char *cmd = argc > 1 ? argv[1] : "sys.ping";
    const char *data = argc > 2 ? argv[2] : "{}";
    int timeout = argc > 3 ? atoi(argv[3]) : 5;
    const char *seq_file = NULL;
    int gap_ms = 20;
    int press_ms = 5;
    int bin_hex = 0;
    int first_payload = 4;
    int i, sent = 0, rc;
    char last[HUB_LTCP_MAX_RESPONSE_SIZE];

    for (i = 4; i < argc; i++) {
        if (strncmp(argv[i], "--gap-ms=", 9) == 0) {
            gap_ms = atoi(argv[i] + 9);
            first_payload = i + 1;
        } else if (strncmp(argv[i], "--press-ms=", 11) == 0) {
            press_ms = atoi(argv[i] + 11);
            first_payload = i + 1;
        } else if (strncmp(argv[i], "--seq-file=", 11) == 0) {
            seq_file = argv[i] + 11;
            first_payload = i + 1;
        } else if (strcmp(argv[i], "--bin-hex") == 0) {
            bin_hex = 1;
            first_payload = i + 1;
        } else {
            break;
        }
    }

    if (seq_file && seq_file[0]) {
        char *text = read_sequence_file(seq_file);
        if (!text) {
            perror("open sequence file");
            return 1;
        }
        /* One fresh connection per report, as it has always been. */
        rc = hub_ltcp_sequence(cmd, data, timeout, text, gap_ms, press_ms, last, sizeof(last),
                               &sent, 0, 0);
        free(text);
        rc = helper_exit_code(rc);
        if (rc != 0) return rc;
        printf("seq_sent=%d last=%s\n", sent, last[0] ? last : "no response");
        return 0;
    }

    if (first_payload < argc) {
        int multiple = (argc - first_payload) > 1;
        for (i = first_payload; i < argc; i++) {
            if (strcmp(cmd, "bthid.report") == 0) {
                rc = hub_ltcp_ensure_bthid_report_ready(NULL, data, timeout, 0);
                if (rc != HUB_LTCP_OK) return helper_exit_code(rc);
            }
            rc = hub_ltcp_once(cmd, data, timeout, argv[i], last, sizeof(last), bin_hex, 0);
            rc = helper_exit_code(rc);
            if (rc != 0) return rc;
            sent++;
            if (multiple) usleep((useconds_t)gap_ms * 1000);
        }
        if (multiple) {
            printf("seq_sent=%d last=%s\n", sent, last[0] ? last : "no response");
        } else {
            printf("%s\n", last[0] ? last : "no response");
        }
        return 0;
    }

    if (strcmp(cmd, "bthid.report") == 0) {
        rc = hub_ltcp_ensure_bthid_report_ready(NULL, data, timeout, 0);
        if (rc != HUB_LTCP_OK) return helper_exit_code(rc);
    }
    rc = hub_ltcp_once(cmd, data, timeout, NULL, last, sizeof(last), bin_hex, 0);
    rc = helper_exit_code(rc);
    if (rc != 0) return rc;
    printf("%s\n", last[0] ? last : "no response");
    return 0;
}
