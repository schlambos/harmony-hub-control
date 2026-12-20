#!/bin/sh
# Builds and runs test_bt_pairing_record.c: the engine's stock Bluetooth
# pairing record (#308) and the Bluetooth path's bounded waits (#288). Every
# file it touches lives in a fresh directory; nothing reaches a hub, a radio or
# the network. Run from the repository root (tools/ci/run_suites.sh does).
set -e
dir=$(mktemp -d "${TMPDIR:-/tmp}/codex-bt-pairing-record.XXXXXX")
trap 'rm -rf "$dir"' EXIT
${CC:-cc} -std=gnu99 -O1 -w -I payload/source -I payload/source/webui \
  -DTEST_DIR="\"$dir\"" \
  -DDEVICE_LIST="\"$dir/DeviceList.json\"" \
  -DENGINE_BT_SETTINGS="\"$dir/engine/settings\"" \
  -DBT_LINKKEYS_ROOT="\"$dir/bluetooth\"" \
  -DRESOURCE_BACKUP_DIR="\"$dir/backups\"" \
  -DBT_ROUTE_LOG="\"$dir/bt-route.log\"" \
  -DRESOURCE_RELOAD_FLAG="\"$dir/reload_resources\"" \
  -DCODEX_HAL_LTCP_BIN="\"$dir/codex_hal_ltcp\"" \
  -DPAIRING_MARKER_DIR="\"$dir/markers\"" \
  -DBT_PAIRING_SESSION="\"$dir/pairing-session\"" \
  -DBTHID_LOCK_PATH="\"$dir/codex-bthid.lock\"" \
  -DBTHID_STAMP_PATH="\"$dir/codex-bthid.last\"" \
  -DHUB_LTCP_PORT=16799 \
  -DBT_DISCOVERABLE_OFF_CMD='"true"' \
  -o "$dir/test" tools/bt-pairing-record-test/test_bt_pairing_record.c
timeout 180 "$dir/test"
