#!/bin/sh
# Builds and runs the wifi5g host tests: the C harness (country= in
# save_wifi, built-in identity pinning, /api/usb-wifi kernel gating) and
# the shell service tests (promotion, rollback, fallback watchdog,
# recovery AP, overview). Nothing reaches a hub or a radio. Run from the
# repository root (tools/ci/run_suites.sh does).
set -e
dir=$(mktemp -d "${TMPDIR:-/tmp}/codex-wifi5g.XXXXXX")
trap 'rm -rf "$dir"' EXIT
mkdir -p "$dir/netsys"
${CC:-cc} -std=gnu99 -O1 -w -I payload/source -I payload/source/webui \
  -DTEST_DIR="\"$dir\"" \
  -DUSB_WIFI_LOCK="\"$dir/usb-wifi.lock\"" \
  -o "$dir/test" tools/wifi5g-test/test_wifi5g.c
timeout 120 "$dir/test"
python3 tools/wifi5g-test/test_service.py
