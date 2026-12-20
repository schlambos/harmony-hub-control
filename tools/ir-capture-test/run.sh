#!/bin/sh
# Builds and runs test_ir_capture.c with codex_webui's DeviceList in a fresh
# directory. Run from the repository root (tools/ci/run_suites.sh does).
set -e
dir=$(mktemp -d "${TMPDIR:-/tmp}/codex-ir-capture.XXXXXX")
trap 'rm -rf "$dir"' EXIT
${CC:-cc} -std=gnu99 -O1 -w -I payload/source -I payload/source/webui \
  -DTEST_DIR="\"$dir\"" \
  -DDEVICE_LIST="\"$dir/DeviceList.json\"" \
  -DENGINE_COOKIES="\"$dir/cookies\"" \
  -DENGINE_SETTINGS="\"$dir/settings\"" \
  -DPAIRING_MARKER_DIR="\"$dir/markers\"" \
  -o "$dir/test" tools/ir-capture-test/test_ir_capture.c
"$dir/test"
