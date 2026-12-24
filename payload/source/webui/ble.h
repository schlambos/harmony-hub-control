#ifndef WEBUI_BLE_H
#define WEBUI_BLE_H

#include "config_paths.h"

int switch2_run_hcitool(char *const argv[], char *out, size_t outlen, int *hci_status);
int switch2_parse_mac(const char *text, unsigned char out[6]);
int switch2_parse_pid(const char *text, unsigned char out[2]);
int switch2_execute_wake_burst(
    const unsigned char switch2_mac[6],
    const unsigned char controller_mac[6],
    const unsigned char pid[2],
    char *err,
    size_t errlen
);
int xgimi_execute_wake_burst(
    const unsigned char target_mac[6],
    int counter_override,
    int dwell_ms,
    char *err,
    size_t errlen
);

#endif /* WEBUI_BLE_H */
