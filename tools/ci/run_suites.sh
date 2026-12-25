#!/bin/sh
# The merge gate's test suites: every suite that needs no hub and no network.
# CI runs this (.github/workflows/ci.yml); run it yourself the same way:
#
#   sh tools/ci/run_suites.sh            # all suites
#   sh tools/ci/run_suites.sh sim lua-*  # only the named ones (sh patterns)
#
# Every suite runs even after one fails, so one run shows every failure.
# tools/ci/quarantine.txt lists the suites that already fail on main: those
# are reported, not counted. A quarantined suite that passes fails the run,
# so its line gets deleted in the change that fixed it.
#
# Needs node, python3, luajit, a host C compiler, ripgrep and bun (the pinned
# version: docs/CI.md). A missing tool fails the suites that use it.
#
# The suites are written on macOS. On Linux (CI) a few tests can't pass for
# reasons of the host, so they are left out there and only there; the note
# this prints and docs/CI.md say which.
set -u

HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
REPO_ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)
QUARANTINE="$HERE/quarantine.txt"
LOGS=$(mktemp -d "${TMPDIR:-/tmp}/melodious-suites.XXXXXX")
trap 'rm -rf "$LOGS"' EXIT HUP INT TERM
cd "$REPO_ROOT"

LUA=tools/touch-validator

# Tests that need a macOS host. Linux leaves them out:
# - installer-contract's turn-off tests boot the hub's rcS.local with the
#   host's tools. Its stock lines use ${TDE:0:1} and a sed script that dash
#   and GNU sed reject (the hub's BusyBox and macOS accept both).
SIM_SKIP="" INSTALLER_SKIP=""
if [ "$(uname -s)" = Linux ]; then
  INSTALLER_SKIP="SingleStateTurnOffOnFlow SingleStateBootAndDefenseInDepth.test_real_rcs_local_with_melodious_off_invokes_zero_codex_and_zero_bind_mounts"
  echo "note: on Linux, left out: installer-contract's rcS.local boot tests (they need a macOS host; docs/CI.md)"
fi

# Suites whose tests wait on real time and fail now and then on a busy
# machine. One failed run is tried once more and reported as flaky.
FLAKY=""

# name|command, run from the repository root
SUITES="
sim|node --test $SIM_SKIP tools/webui-sim/test/
desktop|node --test desktop/test/*.test.mjs
hygiene|node tools/shipped_copy_hygiene.mjs
shell-smoke|node tools/harmony_shell_smoke.mjs
webui-assets-gzip|cc -std=gnu99 -O1 -w -I payload/source -I payload/source/webui -o $LOGS/test_assets_gzip tools/webui-assets-gzip-test/test_assets_gzip.c && $LOGS/test_assets_gzip
payload-inventory|node tools/payload_bin_inventory.mjs --check
android-jdk|python3 -m unittest discover -s tools/android-jdk-test
repin-absorb|python3 -m unittest tools/ci/test_repin_absorb.py
log-paths|python3 -m unittest tools/ci/test_log_paths.py
home-control-reply|python3 -m unittest tools.ci.test_home_control_reply
breadcrumb|python3 -m unittest tools/ci/test_breadcrumb.py
webui-supervision|python3 -m unittest tools/ci/test_webui_supervision.py
busybox-applets|python3 tools/ci/check_busybox_applets.py
flash-writers|python3 tools/ci/check_flash_writers.py
base64-ubsan|cc -std=gnu99 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -I payload/source -I payload/source/webui -o $LOGS/test_base64 tools/webui-security-test/test_base64.c payload/source/webui/auth.c payload/source/webui/http.c payload/source/webui/io.c payload/source/webui/json.c tools/fuzz/fuzz_stubs.c payload/source/common/hub_io.c payload/source/common/hub_http_parse.c && $LOGS/test_base64
usbd|python3 tools/usbd-test/test_usbd.py
usbmgr-stub|luajit tools/usbd-test/test_usbmgr_stub.lua
python-floor|python3 tools/ci/check_python_floor.py
payload-budget|python3 tools/ci/check_payload_budget.py
payload-budget-test|python3 -m unittest tools/ci/test_payload_budget.py
idle-budget|python3 tools/ci/check_idle_budget.py
idle-budget-test|python3 -m unittest tools/ci/test_idle_budget.py
setup-gates|python3 -m unittest tools/ci/test_setup_gates.py
gateway-assets|PYTHONPATH=web-gateway python3 -m unittest discover -s web-gateway/tests -p test_webui_overlays.py
activity-ui-model|node tools/activity_ui_model_smoke.mjs
installer-contract|python3 tools/ci/unittest_except.py tools/installer_contract_smoke.py $INSTALLER_SKIP
ssh-key-only|python3 tools/ssh_key_only_smoke.py
restore-backup|python3 tools/restore_backup_smoke.py
release|python3 -m unittest discover -s tools/releases -p 'test_*.py'
gpl-pins|python3 tools/releases/stage_gpl_sources.py verify
docker-manager|python3 -m unittest discover -s docker/tests
ha-inventory|python3 tools/test_ha_device_inventory.py
bt-hid-smoke|sh tools/bluetooth_hid_smoke.sh
codex-ble|sh tools/codex-ble-test/run.sh
bt-harmony-smoke|python3 tools/bt_harmony_webui_smoke.py
hub-root-tests|PYTHONPATH=tools/hub-root python3 -m unittest discover -s tools/hub-root/tests
hwreg-offline|PYTHONPATH=tools/hw-regression python3 -m unittest discover -s tools/hw-regression/tests
catalog-callback|PYTHONPATH=. python3 tools/catalog/test_callback.py
catalog-probe|python3 tools/catalog/test_probe.py
catalog-protocol-fetch|python3 tools/catalog/test_protocol_fetch.py
hal-remotes|python3 -m unittest discover -s tools/hal_remotes
send-problem|cc -std=gnu99 -O1 -w -I payload/source -I payload/source/webui -o $LOGS/test_send_problem tools/send-problem-test/test_send_problem.c && $LOGS/test_send_problem
ir-capture|sh tools/ir-capture-test/run.sh
catalog-builtin|sh tools/catalog-builtin-test/run.sh
ir-edit|sh tools/ir-edit-test/run.sh
pairing-status|sh tools/pairing-status-test/run.sh
pimento-policy|cc -Wall -Wextra -Werror -I build/kernel6-sprint1/drivers -o $LOGS/pimento_policy_test build/kernel6-sprint1/tests/pimento_policy_test.c && $LOGS/pimento_policy_test
mtdflash|cc -Wall -Wextra -Werror -o $LOGS/mtdflash_test build/kernel6-sprint1/tests/mtdflash_test.c && $LOGS/mtdflash_test
k6-loader|cc -Wall -Wextra -Werror -o $LOGS/loader_test build/kernel6-sprint1/tests/loader_test.c && $LOGS/loader_test
k6-stage-recovery|cc -Wall -Wextra -Werror -o $LOGS/stage_recovery_test build/kernel6-sprint1/tests/stage_recovery_test.c && $LOGS/stage_recovery_test
k6-recovery-api|cc -Wall -Wextra -Werror -o $LOGS/recovery_api_test build/kernel6-sprint1/tests/recovery_api_test.c && $LOGS/recovery_api_test
k6-unlzma|cc -Wall -Wextra -Werror -I build/kernel6-sprint1/initramfs -o $LOGS/unlzma_test build/kernel6-sprint1/tests/unlzma_test.c && $LOGS/unlzma_test
k6-bluetoothd|sh build/kernel6-sprint1/tests/bluetoothd_wrapper_test.sh
k6-mtd4-builder|python3 build/kernel6-sprint1/tests/test_build_migrated_mtd4.py
k6-i2s|cc -Wall -Wextra -Werror -Wno-unused-parameter -Wno-sign-compare -I build/kernel6-sprint1/tests/host-shim -I build/kernel6-sprint1/drivers -o $LOGS/harmony_i2s_state_test build/kernel6-sprint1/tests/harmony_i2s_state_test.c && $LOGS/harmony_i2s_state_test
k6-dongle|sh build/kernel6-sprint1/tests/dongle_storage_test.sh
night-mode|sh tools/night-mode-test/run.sh
pairing-engine|sh tools/pairing-engine-test/run.sh
bt-pairing-record|sh tools/bt-pairing-record-test/run.sh
bt-preconnect|sh tools/bt-preconnect-test/run.sh
bt-typing-type|sh tools/bt-typing-type-test/run.sh
tv-routes-origin|cc -std=gnu99 -O1 -w -I payload/source -I payload/source/webui -o $LOGS/test_tv_routes_origin tools/tv-routes-origin-test/test_tv_routes_origin.c && $LOGS/test_tv_routes_origin
device-state|cc -std=gnu99 -O1 -w -I payload/source -I payload/source/webui -o $LOGS/test_device_state tools/device-state-test/test_device_state.c && $LOGS/test_device_state
writer-memory|sh tools/writer-memory-test/run.sh
device-screen-rows|cc -std=gnu99 -O1 -w -I payload/source -I payload/source/webui -o $LOGS/test_device_screen_rows tools/device-screen-rows-test/test_device_screen_rows.c && $LOGS/test_device_screen_rows
webui-security|sh tools/webui-security-test/run.sh
wifi3|sh tools/wifi3-test/run.sh
wifi5g|sh tools/wifi5g-test/run.sh
backup-restore|sh tools/backup-restore-test/run.sh
usb-eth-logic|cc -Wall -Wextra -Wno-deprecated-declarations -o $LOGS/test_usbeth_logic tools/usb-eth-test/test_usbeth_logic.c && $LOGS/test_usbeth_logic
usb-eth-service|PYTHONPATH=tools/usb-eth-test python3 -m unittest test_service.ServiceTests
usb-eth-cable|PYTHONPATH=tools/usb-eth-test python3 -m unittest test_service.CableTests
usb-eth-guard|python3 tools/usb-eth-test/test_guard.py
activity-json-semantic|sh tools/activity_json_semantic_smoke.sh
fuzz-corpus|sh tools/fuzz/run_fuzz.sh --corpus-only
activity-offline-guard|sh tools/activity_offline_guard.sh
hub-client|python3 tools/hub-client-test/test_hub_clients.py
hub-broker|python3 tools/hub-broker-test/test_hub_broker.py
sysread|sh tools/sysread-test/run.sh
remote-diag|sh tools/remote-diag-test/run.sh
md5|cc -std=gnu99 -O1 -w -I payload/source -I payload/source/webui -o $LOGS/test_md5 tools/md5-test/test_md5.c payload/source/webui/sysread.c payload/source/webui/io.c payload/source/webui/proc.c payload/source/webui/hub_broker.c payload/source/webui/hub_ltcp.c payload/source/webui/hub_hbus.c payload/source/common/hub_io.c payload/source/common/hub_ltcp_wire.c && $LOGS/test_md5
hbus-notification|cc -std=c99 -O2 -I payload/source/webui -o $LOGS/codex_hbus_host payload/source/codex_hbus.c payload/source/webui/hub_hbus.c && python3 tools/hbus_notification_smoke.py $LOGS/codex_hbus_host
lua-barrier|luajit $LUA/codexactivity-barrier-test.lua
lua-fresh-hub|luajit $LUA/codexactivity-fresh-hub-test.lua
lua-device-screens|luajit $LUA/codexactivity-device-screens-test.lua
lua-ha-devices|luajit $LUA/codexactivity-ha-devices-test.lua
lua-automation-devices|luajit $LUA/codexactivity-automation-devices-test.lua
lua-androidtv-devices|luajit $LUA/codexactivity-androidtv-devices-test.lua
lua-fw4116-ip-send|luajit $LUA/codexactivity-fw4116-ip-send-test.lua
lua-step-logging|luajit $LUA/codexactivity-step-logging-test.lua
lua-held-steps|luajit $LUA/stock-engine-held-step-test.lua
lua-ha-script-start|luajit $LUA/stock-engine-ha-script-start-test.lua
lua-hard-key-sequence|luajit $LUA/stock-engine-hard-key-sequence-test.lua
lua-bt-repair|luajit $LUA/stock-engine-bt-repair-test.lua
lua-outcome|luajit $LUA/codexactivity-outcome-test.lua
lua-outcome-e2e|luajit $LUA/codexoutcome-e2e-test.lua
lua-device-state|luajit $LUA/codexactivity-device-state-test.lua
lua-ir-output|luajit $LUA/codexactivity-ir-output-test.lua
lua-double-off|luajit $LUA/codexactivity-double-off-test.lua
lua-switch2-devices|luajit $LUA/codexactivity-switch2-devices-test.lua
lua-sonos-devices|luajit $LUA/codexactivity-sonos-devices-test.lua
lua-ble-devices|luajit $LUA/codexactivity-ble-devices-test.lua
lua-wol-devices|luajit $LUA/codexactivity-wol-devices-test.lua
wol-packet|sh tools/wol/wol_test.sh
lua-webos-devices|luajit $LUA/codexactivity-webos-devices-test.lua
lua-home-buttons|luajit $LUA/codexactivity-home-buttons-test.lua
lua-remote-background|luajit $LUA/codexactivity-remote-background-test.lua
lua-remote-images|luajit $LUA/codexactivity-remote-images-test.lua
lua-favorites|luajit $LUA/codexactivity-favorites-test.lua
lua-favorite-actions|luajit $LUA/stock-engine-favorite-action-test.lua
lua-remote-map-repair|luajit $LUA/codexactivity-remote-map-repair-test.lua
lua-touch-controls|luajit $LUA/codexactivity-touch-controls-test.lua
lua-validate|luajit $LUA/codexactivity-validate-test.lua tools/webui-sim/fixtures/touch-maplist.json
lua-guards|luajit $LUA/netservicestarter-guards-test.lua
lua-cloud-dns|luajit $LUA/netservicestarter-cloud-dns-test.lua
lua-ultimate-sync|luajit $LUA/netservicestarter-ultimate-test.lua
lua-skin-refresh|luajit $LUA/netservicestarter-skin-refresh-test.lua
lua-mode2|luajit $LUA/netservicestarter-mode2-test.lua
lua-elite-favorites|luajit $LUA/netservicestarter-elite-favorites-test.lua
lua-restrictions|luajit $LUA/netservicestarter-restrictions-test.lua
lua-lan-advertise|luajit $LUA/netservicestarter-lan-advertise-test.lua
lua-broadcast-wrap|luajit $LUA/netservicestarter-broadcast-wrap-test.lua
lua-sandbox-globals|luajit $LUA/netservicestarter-sandbox-globals-test.lua
lua-payload-globals|luajit $LUA/payload-globals-test.lua
lua-main-locals|luajit $LUA/lua-main-locals-test.lua
lua-repeating-log-guard|luajit $LUA/lua-repeating-log-guard-test.lua
lua-worker-loop|luajit $LUA/codexactivity-worker-loop-test.lua
plugin-vault|cc -std=gnu99 -O1 -w -I payload/source -I payload/source/webui -o $LOGS/plugin_vault_test tools/plugins/vault_test.c payload/source/plugins/vault.c payload/source/plugins/proto.c payload/source/plugins/wire.c payload/source/webui/semjson.c payload/source/webui/io.c payload/source/common/hub_io.c && $LOGS/plugin_vault_test
plugin-broker|cc -std=gnu99 -O1 -w -I payload/source -o $LOGS/plugin_broker_test tools/plugins/broker_test.c && $LOGS/plugin_broker_test
plugin-test-switch|python3 tools/plugins/test_no_test_switch.py
plugin-mpk-validate|sh tools/plugins/validate_mpks.sh
plugin-wii|sh tools/wii/worker_test.sh
plugin-row-commands|sh tools/plugins/test_row_commands.sh
http-worker|sh tools/http-devices-test/projection_test.sh && python3 tools/http-devices-test/test_requests.py
lua-ntp|luajit $LUA/netservicestarter-ntp-test.lua
lua-settings-put|luajit $LUA/netservicestarter-settings-put-test.lua
lua-mqtt|luajit $LUA/codexmqtt-test.lua
lua-ha-automation|luajit $LUA/haautomation-test.lua
engine-boot|sh tools/engine-boot-test/run.sh
engine-boot-routes|sh tools/engine-boot-test/run.sh --routes
engine-boot-webui|sh tools/engine-boot-test/run.sh --webui
engine-boot-mode2|sh tools/engine-boot-test/run.sh --mode2
hub-vm|sh tools/hub-vm/ci.sh
"

quarantined() {
  grep -q "^$1[[:space:]]" "$QUARANTINE" 2>/dev/null
}

selected() {
  [ "$#" -eq 1 ] && return 0
  _name=$1
  shift
  for _pattern in "$@"; do
    # shellcheck disable=SC2254
    case $_name in $_pattern) return 0 ;; esac
  done
  return 1
}

group() { [ -n "${GITHUB_ACTIONS:-}" ] && echo "::group::$1"; return 0; }
endgroup() { [ -n "${GITHUB_ACTIONS:-}" ] && echo "::endgroup::"; return 0; }

passed="" failed="" known="" fixed="" ran=0
while IFS='|' read -r name command; do
  [ -n "$name" ] || continue
  selected "$name" "$@" || continue
  ran=$((ran + 1))
  log="$LOGS/$name.log"
  start=$(date +%s)
  if sh -c "$command" > "$log" 2>&1 < /dev/null; then rc=0; else rc=$?; fi
  case " $FLAKY " in
    *" $name "*)
      if [ "$rc" -ne 0 ]; then
        echo "FLAKY  $name: failed once, trying again; the first run's failures:"
        grep -E '^(FAIL|ERROR): ' "$log" || tail -n 20 "$log"
        if sh -c "$command" > "$log" 2>&1 < /dev/null; then rc=0; else rc=$?; fi
      fi
      ;;
  esac
  took=$(($(date +%s) - start))
  if [ "$rc" -eq 0 ]; then
    if quarantined "$name"; then
      fixed="$fixed $name"
      echo "FIXED  $name (${took}s): quarantined but passes; delete its line from tools/ci/quarantine.txt"
    else
      passed="$passed $name"
      echo "ok     $name (${took}s)"
    fi
    continue
  fi
  if quarantined "$name"; then
    known="$known $name"
    echo "KNOWN  $name (${took}s): fails as on main, see tools/ci/quarantine.txt"
  else
    failed="$failed $name"
    echo "FAIL   $name (${took}s, exit $rc)"
  fi
  group "$name output (last 80 lines)"
  tail -n 80 "$log"
  endgroup
done <<EOF
$SUITES
EOF

count() { echo "$1" | wc -w | tr -d ' '; }
echo
echo "suites: $(count "$passed") passed, $(count "$failed") failed, $(count "$known") known failures (quarantined), $(count "$fixed") quarantined but passing"
if [ "$ran" -eq 0 ]; then
  echo "no suite matched: $*" >&2
  exit 2
fi
[ -z "$failed" ] || echo "failed:$failed"
[ -z "$fixed" ] || echo "quarantined but passing:$fixed"
[ -z "$failed" ] && [ -z "$fixed" ]
