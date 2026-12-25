#!/bin/sh
# Builds and runs test_catalog_builtin.c with codex_webui's DeviceList and
# ProtocolList in a fresh directory. Run from the repository root
# (tools/ci/run_suites.sh does).
set -e
dir=$(mktemp -d "${TMPDIR:-/tmp}/codex-catalog-builtin.XXXXXX")
trap 'rm -rf "$dir"' EXIT
${CC:-cc} -std=gnu99 -O1 -w -I payload/source -I payload/source/webui \
  -DTEST_DIR="\"$dir\"" \
  -DDEVICE_LIST="\"$dir/DeviceList.json\"" \
  -DPROTOCOL_LIST="\"$dir/ProtocolList.json\"" \
  -DRESOURCE_BACKUP_DIR="\"$dir/backups\"" \
  -DRESOURCE_RELOAD_FLAG="\"$dir/reload_resources\"" \
  -DENGINE_COOKIES="\"$dir/cookies\"" \
  -DENGINE_SETTINGS="\"$dir/settings\"" \
  -DPAIRING_MARKER_DIR="\"$dir/markers\"" \
  -o "$dir/test" tools/catalog-builtin-test/test_catalog_builtin.c
"$dir/test"
