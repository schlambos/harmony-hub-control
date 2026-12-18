#!/bin/sh
# Builds and runs test_bt_typing_type.c: what the typing helper
# (codex_bthid_keyboard) and the report gate (webui/hub_ltcp.c) ask hal
# before a key report, and which type the report speaks.  A fake hal in
# the test binary models stock hal's Bluetooth HID dialect: a status with
# no data reports the live link, a status with data connects that type
# (dropping a live link of another type), and a report connects its own
# type before it is sent.  Nothing reaches a hub, a radio or the network;
# the fake listens on loopback only.  Run from the repository root
# (tools/ci/run_suites.sh does).
set -e
dir=$(mktemp -d "${TMPDIR:-/tmp}/codex-bt-typing-type.XXXXXX")
trap 'rm -rf "$dir"' EXIT
${CC:-cc} -std=gnu99 -O1 -w -I payload/source/common -I payload/source -I payload/source/webui \
  -o "$dir/test" tools/bt-typing-type-test/test_bt_typing_type.c -lpthread
timeout 120 "$dir/test"
