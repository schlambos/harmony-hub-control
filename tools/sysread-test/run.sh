#!/bin/sh
# Builds and runs tools/sysread-test/test_sysread.c: the direct log reads
# against fixtures, with the log paths pointed at a temp directory and a stub
# logread on PATH. No hub, no network (tools/ci/run_suites.sh runs it).
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
dir=$(mktemp -d "${TMPDIR:-/tmp}/codex-sysread.XXXXXX")
trap 'rm -rf "$dir"' EXIT HUP INT TERM

${CC:-cc} -std=gnu99 -O1 -w -I "$ROOT/payload/source/common" -I "$ROOT/payload/source" -I "$ROOT/payload/source/webui" \
    -DINIT_LOG="\"$dir/init.log\"" \
    -DRECOVERY_LOG="\"$dir/recovery.log\"" \
    -DBTHID_KEYBOARD_LOG="\"$dir/bthid.log\"" \
    -DIR_EVENT_LOG="\"$dir/ir.log\"" \
    -DBREADCRUMB_LOG="\"$dir/breadcrumb.log\"" \
    -o "$dir/test_sysread" \
    "$ROOT/tools/sysread-test/test_sysread.c" \
    "$ROOT/payload/source/webui/sysread.c" \
    "$ROOT/payload/source/webui/io.c" \
    "$ROOT/payload/source/webui/proc.c" \
    "$ROOT/payload/source/webui/hub_broker.c" \
    "$ROOT/payload/source/webui/hub_ltcp.c" \
    "$ROOT/payload/source/webui/hub_hbus.c" \
    "$ROOT/payload/source/common/hub_io.c" \
    "$ROOT/payload/source/common/hub_ltcp_wire.c"

SYSREAD_TEST_DIR="$dir" "$dir/test_sysread"
