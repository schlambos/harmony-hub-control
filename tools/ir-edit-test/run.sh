#!/bin/sh
# Builds and runs test_ir_edit.c with codex_webui's resource files in a fresh
# directory. Run from the repository root (tools/ci/run_suites.sh does).
set -e
dir=$(mktemp -d "${TMPDIR:-/tmp}/codex-ir-edit.XXXXXX")
trap 'rm -rf "$dir"' EXIT
${CC:-cc} -std=gnu99 -O1 -w -I payload/source -I payload/source/webui \
  -DTEST_DIR="\"$dir\"" \
  -DDEVICE_LIST="\"$dir/DeviceList.json\"" \
  -DACTIVITY_LIST="\"$dir/ActivityList.json\"" \
  -DMAP_LIST="\"$dir/MapList.json\"" \
  -DFUNCTION_LIST="\"$dir/FunctionList.json\"" \
  -DPROTOCOL_LIST="\"$dir/ProtocolList.json\"" \
  -DAUTOMATION_CONFIG="\"$dir/AutomationConfig.json\"" \
  -DRESOURCES_DIR="\"$dir/resources\"" \
  -DRESOURCE_BACKUP_DIR="\"$dir/backups\"" \
  -DRESOURCE_RELOAD_FLAG="\"$dir/reload_resources\"" \
  -DHUB_ID_FILE="\"$dir/hub_id\"" \
  -DENGINE_COOKIES="\"$dir/cookies\"" \
  -DENGINE_SETTINGS="\"$dir/settings\"" \
  -DPAIRING_MARKER_DIR="\"$dir/markers\"" \
  -o "$dir/test" tools/ir-edit-test/test_ir_edit.c
"$dir/test"
