#!/bin/sh
# Builds and runs test_bt_preconnect.c: what POST /api/ir-send does about a
# Bluetooth device's link before it hands the key to the engine (#550, #288).
# Stub hcitool, hciconfig, hal (codex_hal_ltcp) and engine (codex_hbus) log
# every call; the stub hal brings the link up when it is asked to connect.
# Every file lives in a fresh directory; nothing reaches a hub, a radio or the
# network. Run from the repository root (tools/ci/run_suites.sh does).
set -e
dir=$(mktemp -d "${TMPDIR:-/tmp}/codex-bt-preconnect.XXXXXX")
trap 'rm -rf "$dir"' EXIT
mkdir "$dir/bin"
# Source-level guard: both press paths (a tap and a hold) take the Bluetooth
# step through bt_press_preconnect, never the pairing flow's connect directly.
test "$(grep -c 'bt_connection = bt_press_preconnect(device_id' payload/source/webui/routes_ir.c)" = 1
test "$(grep -c 'bt = bt_press_preconnect(device_id' payload/source/webui/routes_ir.c)" = 1
test "$(grep -c 'ensure_ir_bluetooth_connection(device_id' payload/source/webui/routes_ir.c)" = 0

cat >"$dir/bin/hcitool" <<EOF
#!/bin/sh
printf '%s\n' "hcitool \$*" >>"$dir/calls.log"
if [ "\$1" = con ]; then
  echo "Connections:"
  cat "$dir/con" 2>/dev/null || true
fi
exit 0
EOF
cat >"$dir/bin/hciconfig" <<EOF
#!/bin/sh
printf '%s\n' "hciconfig \$*" >>"$dir/calls.log"
exit 0
EOF
# codex_hal_ltcp <cmd> <params> <timeout>: logs the call. bthid.connect brings
# the link up (authenticated and encrypted) unless hal-refuses exists.
cat >"$dir/bin/codex_hal_ltcp" <<EOF
#!/bin/sh
printf '%s\n' "hal \$1 \$2" >>"$dir/calls.log"
if [ -f "$dir/hal-refuses" ]; then
  echo '{"id":1,"code":500}'
  exit 0
fi
if [ "\$1" = bthid.connect ]; then
  addr=\$(echo "\$2" | sed 's/.*"bdaddr":"\([^"]*\)".*/\1/')
  printf '\t< ACL %s handle 11 state 1 lm MASTER AUTH ENCRYPT\n' "\$addr" >"$dir/con"
fi
echo '{"id":1,"code":200}'
EOF
# codex_hbus <hub> <cmd> <params>: the engine. Answers 505 when engine-505 exists.
cat >"$dir/bin/codex_hbus" <<EOF
#!/bin/sh
printf '%s %s\n' "\$2" "\$3" >>"$dir/hbus.log"
if [ -f "$dir/engine-505" ]; then
  echo '{"cmd":"harmony.engine?holdaction","code":505,"msg":"Bluetooth device not reachable"}'
else
  echo '{"cmd":"harmony.engine?holdaction","code":200,"msg":"OK"}'
fi
EOF
chmod +x "$dir/bin/"*
echo 12345678 >"$dir/hub_id"
PATH="$dir/bin:$PATH"
export PATH
${CC:-cc} -std=gnu99 -O1 -w -I payload/source -I payload/source/webui \
  -DTEST_DIR="\"$dir\"" \
  -DDEVICE_LIST="\"$dir/DeviceList.json\"" \
  -DHUB_ID_FILE="\"$dir/hub_id\"" \
  -DBT_TARGET_FILE="\"$dir/bthid_target\"" \
  -DBT_DEVICE_STORE="\"$dir/bt-devices.json\"" \
  -DBT_PROFILE_FILE="\"$dir/bthid_profile\"" \
  -DIR_EVENT_LOG="\"$dir/ir-events.log\"" \
  -DHUB_FALLBACK_STAMP="\"$dir/fallback.stamp\"" \
  -DCODEX_HAL_LTCP_BIN="\"$dir/bin/codex_hal_ltcp\"" \
  -DCODEX_HBUS_BIN="\"$dir/bin/codex_hbus\"" \
  -o "$dir/test" tools/bt-preconnect-test/test_bt_preconnect.c
timeout 120 "$dir/test"
