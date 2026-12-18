#!/bin/sh
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
TMP_DIR=$(mktemp -d "${TMPDIR:-/tmp}/codex-bthid-smoke.XXXXXX")
trap 'rm -rf "$TMP_DIR"' EXIT HUP INT TERM

CC_BIN=${CC:-cc}
"$CC_BIN" -std=gnu99 -Wall -Wextra -I "$ROOT/payload/source/common" \
  -I "$ROOT/payload/source" -o "$TMP_DIR/codex_bthid_keyboard" \
  "$ROOT/payload/source/codex_bthid_keyboard.c" \
  "$ROOT/payload/source/common/hub_io.c" \
  "$ROOT/payload/source/common/hub_ltcp_wire.c"
"$TMP_DIR/codex_bthid_keyboard" --self-test

"$CC_BIN" -std=gnu99 -Wall -Wextra -fsyntax-only \
  -I "$ROOT/payload/source/common" -I "$ROOT/payload/source" -I "$ROOT/payload/source/webui" \
  "$ROOT/payload/source/codex_hal_ltcp.c" \
  "$ROOT/payload/source/webui/hub_ltcp.c" \
  "$ROOT/payload/source/webui/hub_hbus.c" \
  "$ROOT/payload/source/common/hub_io.c" \
  "$ROOT/payload/source/common/hub_ltcp_wire.c"
for _src in $(cat "$ROOT/payload/source/webui/SOURCES"); do
  "$CC_BIN" -std=gnu99 -Wall -Wextra -fsyntax-only \
    -I "$ROOT/payload/source" -I "$ROOT/payload/source/webui" \
    "$ROOT/$_src"
done
"$CC_BIN" -std=gnu99 -Wall -Wextra -fsyntax-only \
  -I "$ROOT/payload/source/common" \
  "$ROOT/payload/source/codex_bt_pair_agent.c"

grep -q 'no live Bluetooth HID connection' \
  "$ROOT/payload/source/codex_bthid_keyboard.c"
grep -q 'last_native_code != 200' \
  "$ROOT/payload/source/codex_bthid_keyboard.c"
grep -q 'native_hid_ready' \
  "$ROOT/payload/source/codex_bthid_keyboard.c"
# The LTCP client moved into the shared unit codex_webui links too.
grep -q 'ensure_bthid_report_ready' \
  "$ROOT/payload/source/webui/hub_ltcp.c"
grep -q 'refusing bthid.report while native HID state is not connected' \
  "$ROOT/payload/source/webui/hub_ltcp.c"
grep -q 'O_WRONLY | O_CREAT | O_EXCL' \
  "$ROOT/payload/source/common/hub_io.c"
grep -q 'profileRegistered' \
  "$ROOT/payload/source/webui/routes_bt.c"
grep -q 'start_bt_pair_agent' \
  "$ROOT/payload/source/webui/routes_bt.c"
grep -q 'ensure_bt_hid_control_runtime' \
  "$ROOT/payload/source/webui/routes_bt.c"
grep -q 'bt_connection_authenticated' \
  "$ROOT/payload/source/webui/routes_bt.c"
grep -q 'ensure_ir_bluetooth_connection' \
  "$ROOT/payload/source/webui/routes_ir.c"
grep -q 'find_ir_bluetooth_target' \
  "$ROOT/payload/source/webui/routes_ir.c"
grep -q 'bt_preconnect' \
  "$ROOT/payload/source/webui/routes_ir.c"
grep -q 'btConnectionBadge' \
  "$ROOT/payload/source/webui/html_legacy.c"
grep -q 'btRefreshStatus' \
  "$ROOT/payload/source/webui/html_legacy.c"
grep -q -- '--hid-control-daemon' \
  "$ROOT/payload/source/codex_bt_pair_agent.c"
grep -q 'HID_TRANS_GET_REPORT' \
  "$ROOT/payload/source/codex_bt_pair_agent.c"
grep -q 'send_hid_input_report_reply' \
  "$ROOT/payload/source/codex_bt_pair_agent.c"
grep -q 'load_all_link_keys' \
  "$ROOT/payload/source/codex_bt_pair_agent.c"
grep -q 'close_inherited_fds' \
  "$ROOT/payload/source/codex_bt_pair_agent.c"
# #91: hciconfig/hcitool live under /usr/sbin on the hub; try both locations.
grep -q '"/usr/sbin/hciconfig"' \
  "$ROOT/payload/source/codex_bt_pair_agent.c"
grep -q '"/usr/bin/hciconfig"' \
  "$ROOT/payload/source/codex_bt_pair_agent.c"
grep -q '"/usr/sbin/hcitool"' \
  "$ROOT/payload/source/codex_bt_pair_agent.c"
grep -q '"/usr/bin/hcitool"' \
  "$ROOT/payload/source/codex_bt_pair_agent.c"
! grep -q '#define HCICONFIG_CLIENT' \
  "$ROOT/payload/source/codex_bt_pair_agent.c"
! grep -q '#define HCITOOL_CLIENT' \
  "$ROOT/payload/source/codex_bt_pair_agent.c"
# Exec failure and a helper's non-zero exit must stay distinguishable.
grep -q 'exec %s: not found' \
  "$ROOT/payload/source/codex_bt_pair_agent.c"
grep -q '%s exit status=%d' \
  "$ROOT/payload/source/codex_bt_pair_agent.c"
# No shell lookup or helper invocation.
! grep -q 'system(' "$ROOT/payload/source/codex_bt_pair_agent.c"
! grep -q 'popen(' "$ROOT/payload/source/codex_bt_pair_agent.c"
! grep -q 'link-key peer=%s key=' \
  "$ROOT/payload/source/codex_bt_pair_agent.c"
grep -q 'codex-bt-hid-control.pid' \
  "$ROOT/payload/source/webui/config_paths.h"
grep -q -- '--hid-control-daemon' \
  "$ROOT/payload/scripts/init.sh"
grep -q 'codex-bt-hid-control.pid' \
  "$ROOT/payload/scripts/init.sh"
grep -q 'codex_bt_pair_agent.c' \
  "$ROOT/build/build_harmony_tools_kali.sh"
grep -q 'sdp_strip_hid(' \
  "$ROOT/payload/source/codex_bt_pair_agent.c"
grep -q -- '--sdp-att-hide' \
  "$ROOT/payload/source/codex_bt_pair_agent.c"
grep -q 'btkeyboard_target_saved' \
  "$ROOT/payload/source/codex_bt_pair_agent.c"
! grep -q 'SDP_CHECK_INTERVAL' \
  "$ROOT/payload/source/codex_bt_pair_agent.c"
python3 "$ROOT/tools/bt_sdp_battery_smoke.py" "$CC_BIN"

echo "PASS Bluetooth HID authenticated-link, local pairing, GET_REPORT, and SDP guards"
