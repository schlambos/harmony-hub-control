#!/bin/sh
# Builds and runs test_wifi3.c: the WPA3/PMF Wi-Fi config writer under both
# kernel states (stock 2.6.31 refuses SAE and keeps legacy WPA2 bytes; the
# 6.18 + marker state writes transition/WPA3-only). Every file it touches
# lives in a fresh directory; nothing reaches a hub or a radio. Run from
# the repository root (tools/ci/run_suites.sh does).
set -e
dir=$(mktemp -d "${TMPDIR:-/tmp}/codex-wifi3.XXXXXX")
trap 'rm -rf "$dir"' EXIT
${CC:-cc} -std=gnu99 -O1 -w -I payload/source -I payload/source/webui \
  -DTEST_DIR="\"$dir\"" \
  -DWPA_CONFIG="\"$dir/wpa_supplicant.conf\"" \
  -DWIFI_SAE_MARKER="\"$dir/codex-wpa3-capable\"" \
  -DWIFI_OSRELEASE_FILE="\"$dir/osrelease\"" \
  -o "$dir/test" tools/wifi3-test/test_wifi3.c
timeout 120 "$dir/test"
