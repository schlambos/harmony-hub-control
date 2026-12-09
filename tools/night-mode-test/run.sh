#!/bin/sh
# Builds and runs test_night_mode.c: GET/POST /api/night-mode, the "find" action of
# POST /api/led and the "night-mode" feature of GET /api/version, against stand-in files for the
# Linux 6.18 kernel's light driver in a temporary directory. Run from the repository root
# (tools/ci/run_suites.sh does). Nothing touches a hub.
set -e
dir=$(mktemp -d "${TMPDIR:-/tmp}/codex-night-mode.XXXXXX")
trap 'rm -rf "$dir"' EXIT
${CC:-cc} -std=gnu99 -O1 -w -I payload/source -I payload/source/webui \
  -DTEST_DIR="\"$dir\"" \
  -DNIGHT_MODE_SYSFS="\"$dir/night_mode\"" \
  -DLED_FIND_SYSFS="\"$dir/led_find\"" \
  -DNIGHT_MODE_CONF="\"$dir/night_mode.conf\"" \
  -o "$dir/test" tools/night-mode-test/test_night_mode.c
"$dir/test"
