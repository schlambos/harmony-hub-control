#!/bin/sh
# Builds and runs test_sleep_timer.c: GET, POST and DELETE /api/sleep-timer
# against a fake codex_hbus that keeps the engine's sleep timer in files in a
# temporary directory (setsleeptimer, and the sleepTimerId, sleepTimerValue and
# time fields of the state digest). Nothing touches a hub. Run from the
# repository root (tools/ci/run_suites.sh does).
set -e
dir=$(mktemp -d "${TMPDIR:-/tmp}/codex-sleep-timer.XXXXXX")
trap 'rm -rf "$dir"' EXIT
cat >"$dir/codex_hbus" <<'FAKE'
#!/bin/sh
# fake codex_hbus <hub> <cmd> <params>: logs the call, answers like the engine
D=$SLEEP_TEST_DIR
echo "$2 $3" >>"$D/hbus.log"
if [ -f "$D/engine-down" ]; then echo "codex_hbus: cannot connect to the engine"; exit 1; fi
if [ -f "$D/engine-unknown" ]; then
  echo "outcome unknown: the engine did not answer this request; it may or may not have been applied"
  exit 1
fi
act=$(cat "$D/activity"); now=$(cat "$D/now"); id=$(cat "$D/timer_id"); end=$(cat "$D/timer_end")
style=$(cat "$D/style" 2>/dev/null || echo plain)
case "$2" in
  connect.statedigest?get)
    if [ -f "$D/digest-bad" ] || { [ -f "$D/digest-bad-after-set" ] && grep -q setsleeptimer "$D/hbus.log"; }; then
      echo '{"cmd":"connect.statedigest?get","id":"codex-1","code":304,"msg":"OK"}'
      exit 0
    fi
    case "$style" in
      strings) timer="\"sleepTimerId\":$id,\"sleepTimerValue\":\"$end\"" ;;
      float) timer="\"sleepTimerId\":$id,\"sleepTimerValue\":$end.0" ;;
      noend) timer="\"sleepTimerId\":$id" ;;
      noid) timer="\"sleepTimerValue\":$end" ;;
      *) timer="\"sleepTimerId\":$id,\"sleepTimerValue\":$end" ;;
    esac
    echo "{\"cmd\":\"connect.statedigest?get\",\"id\":\"codex-1\",\"code\":200,\"msg\":\"OK\",\"data\":{\"stateVersion\":77,\"activityId\":\"$act\",\"activityStatus\":2,$timer,\"time\":\"$now\",\"updates\":{\"sleepTimerId\":99}}}"
    ;;
  harmony.engine?setsleeptimer)
    iv=${3#*:}; iv=${iv%\}*}
    if [ "$act" = -1 ]; then
      echo '{"cmd":"harmony.engine?setsleeptimer","id":"codex-1","code":200,"msg":"OK","data":{"timerId":-1,"error":{"code":"412","msg":"Activity is not running"}}}'
    elif [ "$iv" = -1 ]; then
      if [ "$id" = -1 ]; then
        echo '{"cmd":"harmony.engine?setsleeptimer","id":"codex-1","code":200,"msg":"OK","data":{"timerId":-1,"error":{"code":"412","msg":"Timer is not set"}}}'
      else
        [ -f "$D/digest-stale" ] || { echo -1 >"$D/timer_id"; echo 0 >"$D/timer_end"; }
        echo '{"cmd":"harmony.engine?setsleeptimer","id":"codex-1","code":200,"msg":"OK","data":{"timerId":-1}}'
      fi
    else
      if [ "$id" = -1 ]; then new=1; else new=$((id + 2)); fi
      [ -f "$D/digest-stale" ] || { echo $new >"$D/timer_id"; echo $((now + iv)) >"$D/timer_end"; }
      echo "{\"cmd\":\"harmony.engine?setsleeptimer\",\"id\":\"codex-1\",\"code\":200,\"msg\":\"OK\",\"data\":{\"timerId\":$new}}"
    fi
    ;;
  *) echo '{"code":200}' ;;
esac
FAKE
chmod +x "$dir/codex_hbus"
echo 12345678 >"$dir/hub_id"
SLEEP_TEST_DIR=$dir
export SLEEP_TEST_DIR
${CC:-cc} -std=gnu99 -O1 -w -I payload/source -I payload/source/webui \
  -DTEST_DIR="\"$dir\"" \
  -DHUB_ID_FILE="\"$dir/hub_id\"" \
  -DCODEX_HBUS_BIN="\"$dir/codex_hbus\"" \
  -DHUBD_SOCKET_PATH="\"$dir/no-broker.sock\"" \
  -DHUB_FALLBACK_STAMP="\"$dir/fallback.stamp\"" \
  -DHUB_BROKER_FALLBACK_COUNT="\"$dir/broker-fallbacks\"" \
  -DHUB_BROKER_FALLBACK_STAMP="\"$dir/broker.stamp\"" \
  -DWEBUI_AUTH_CONFIG="\"$dir/webui_auth.conf\"" \
  -o "$dir/test" tools/sleep-timer-test/test_sleep_timer.c
timeout 120 "$dir/test"
