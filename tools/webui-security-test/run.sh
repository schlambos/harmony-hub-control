#!/bin/sh
# Builds and runs test_webui_security.c: the codex_webui security fixes
# (B1-B6, B8, B12-B15). Every file it touches lives in a fresh directory;
# nothing reaches a hub, a radio or the network. Run from the repository
# root (tools/ci/run_suites.sh does).
set -e
dir=$(mktemp -d "${TMPDIR:-/tmp}/codex-webui-security.XXXXXX")
trap 'rm -rf "$dir"' EXIT
# Source-level guards that a unit test cannot reach: the two Bluetooth
# shell calls must be timed (B13), and the secret .new files must be
# created 0600, not chmodded after the fact (B15).
grep -q 'run_cmd_timed(command, reply, sizeof(reply), BT_CMD_TIMEOUT_MS)' payload/source/webui/routes_ir.c
grep -q 'run_cmd_timed(cmd, reply, sizeof(reply), BT_CMD_TIMEOUT_MS)' payload/source/webui/routes_bt.c
grep -q 'open(MQTT_CONFIG ".new", O_WRONLY | O_CREAT | O_TRUNC, 0600)' payload/source/webui/sysconfig.c
grep -q 'open(WPA_CONFIG ".new", O_WRONLY | O_CREAT | O_TRUNC, 0600)' payload/source/webui/sysconfig.c
${CC:-cc} -std=gnu99 -O1 -w -I payload/source -I payload/source/webui \
  -DTEST_DIR="\"$dir\"" \
  -o "$dir/test" tools/webui-security-test/test_webui_security.c
timeout 120 "$dir/test"
