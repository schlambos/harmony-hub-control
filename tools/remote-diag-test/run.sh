#!/bin/sh
# Builds and runs the remote setup diagnostics tests: the pure logic
# (test_remote_diag.c) and the capture and route (test_remote_diag_capture.c,
# with every path in a temporary directory, a 4 second limit instead of five
# minutes, a short grace after the sync ends and fake_logread.sh instead of logread). Both under ASan and UBSan.
# No hub, no network. tools/ci/run_suites.sh runs it from the repository root.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
dir=$(mktemp -d "${TMPDIR:-/tmp}/codex-remote-diag.XXXXXX")
trap 'kill $(cat "$dir/logread.pid" 2>/dev/null) 2>/dev/null || true; rm -rf "$dir"' EXIT HUP INT TERM

SAN="-fsanitize=address,undefined -fno-sanitize-recover=all"
W="$ROOT/payload/source/webui"
INC="-I $ROOT/payload/source/common -I $ROOT/payload/source -I $W"

# shellcheck disable=SC2086
${CC:-cc} -std=gnu99 -O1 -g $SAN -Wall -Wextra -Wno-unused-function $INC \
    -o "$dir/test_logic" "$ROOT/tools/remote-diag-test/test_remote_diag.c" \
    "$W/remote_diag.c" "$W/json.c" "$W/io.c" "$ROOT/payload/source/common/hub_io.c"
FIXTURES="$ROOT/tools/remote-diag-test/fixtures" "$dir/test_logic"

mkdir -p "$dir/resources" "$dir/fixtures"
cp "$ROOT"/tools/remote-diag-test/fixtures/*.log "$dir/fixtures/"
cp "$ROOT/tools/remote-diag-test/fake_logread.sh" "$dir/fake_logread"
chmod +x "$dir/fake_logread"

# shellcheck disable=SC2086
${CC:-cc} -std=gnu99 -O1 -g $SAN -Wall -Wextra -Wno-unused-function -Wno-unused-parameter $INC \
    -DREMOTE_DIAG_LOG="\"$dir/capture.log\"" \
    -DREMOTE_DIAG_STATE="\"$dir/capture.state\"" \
    -DREMOTE_DIAG_LOCK="\"$dir/capture.lock\"" \
    -DREMOTE_DIAG_PID="\"$dir/capture.pid\"" \
    -DREMOTE_DIAG_MAX_SECONDS=4 \
    -DREMOTE_DIAG_DONE_GRACE_MS=600 \
    -DREMOTE_DIAG_LOGREAD="\"$dir/fake_logread\"" \
    -DREMOTE_DIAG_NO_SYSLOG \
    -DREMOTE_DIAG_REBOOT_CMD="\"echo restarted > $dir/reboot.marker\"" \
    -DTEST_REBOOT_MARKER="\"$dir/reboot.marker\"" \
    -DRESOURCES_DIR="\"$dir/resources\"" \
    -DACCOUNT_PREFERENCES_FILE="\"$dir/preferences\"" \
    -DACCOUNT_STATEDIGEST_FILE="\"$dir/statedigest\"" \
    -DBACKUP_TWO_SCREEN_CONF="\"$dir/two_screen.conf\"" \
    -DHUB_DOCTOR_LOG="\"$dir/hub-doctor.log\"" \
    -DHUB_DOCTOR_REBOOT_FILE="\"$dir/hub-doctor-reboot\"" \
    -o "$dir/test_capture" "$ROOT/tools/remote-diag-test/test_remote_diag_capture.c" \
    "$W/remote_diag.c" "$W/routes_remote_diag.c" "$W/http.c" "$W/auth.c" "$W/io.c" "$W/json.c" \
    "$ROOT/tools/fuzz/fuzz_stubs.c" "$ROOT/payload/source/common/hub_io.c" \
    "$ROOT/payload/source/common/hub_http_parse.c"
FAKE_LOGREAD_DIR="$dir/fixtures" FAKE_LOGREAD_PID="$dir/logread.pid" "$dir/test_capture"

# shellcheck disable=SC2086
${CC:-cc} -std=gnu99 -O1 -g $SAN -Wall -Wextra -Wno-unused-function -Wno-unused-parameter $INC \
    -DREMOTE_DIAG_LOG="\"$dir/capture.log\"" \
    -DREMOTE_DIAG_STATE="\"$dir/capture.state\"" \
    -DREMOTE_DIAG_LOCK="\"$dir/capture.lock\"" \
    -DREMOTE_DIAG_PID="\"$dir/capture.pid\"" \
    -DREMOTE_DIAG_MAX_SECONDS=4 \
    -DREMOTE_DIAG_DONE_GRACE_MS=600 \
    -DREMOTE_DIAG_LOGREAD="\"$dir/fake_logread\"" \
    -DREMOTE_DIAG_NO_SYSLOG \
    -DREMOTE_DIAG_REBOOT_CMD="\"echo restarted > $dir/reboot.marker\"" \
    -DTEST_REBOOT_MARKER="\"$dir/reboot.marker\"" \
    -DRESOURCES_DIR="\"$dir/resources\"" \
    -DACCOUNT_PREFERENCES_FILE="\"$dir/preferences\"" \
    -DACCOUNT_STATEDIGEST_FILE="\"$dir/statedigest\"" \
    -DBACKUP_TWO_SCREEN_CONF="\"$dir/two_screen.conf\"" \
    -DHUB_DOCTOR_LOG="\"$dir/hub-doctor.log\"" \
    -DHUB_DOCTOR_REBOOT_FILE="\"$dir/hub-doctor-reboot\"" \
    -o "$dir/test_send" "$ROOT/tools/remote-diag-test/test_remote_diag_send.c" \
    "$W/remote_diag.c" "$W/routes_remote_diag.c" "$W/http.c" "$W/auth.c" "$W/io.c" "$W/json.c" \
    "$ROOT/tools/fuzz/fuzz_stubs.c" "$ROOT/payload/source/common/hub_io.c" \
    "$ROOT/payload/source/common/hub_http_parse.c"
"$dir/test_send"

# Whatever the tests started must be gone: no capture and no logread.
sleep 1
if [ -f "$dir/capture.pid" ] && kill -0 "$(cat "$dir/capture.pid")" 2>/dev/null; then
    echo "FAIL: a capture process is still running"
    exit 1
fi
if [ -f "$dir/logread.pid" ] && kill -0 "$(cat "$dir/logread.pid")" 2>/dev/null; then
    echo "FAIL: a logread stand-in is still running"
    exit 1
fi
