#!/bin/sh
# Big-endian unit tests for codex_ble (W7): host build always; MIPS build +
# qemu-mips user mode when qemu is installed (true big-endian execution).
# Run from the repository root (tools/ci/run_suites.sh does).
set -e
dir=$(mktemp -d "${TMPDIR:-/tmp}/codex-ble-test.XXXXXX")
trap 'rm -rf "$dir"' EXIT
mkdir -p "$dir/data"

${CC:-cc} -std=gnu99 -O1 -Wall -Wextra -I payload/source/codex_ble \
  -o "$dir/test_codex_ble" \
  tools/codex-ble-test/test_codex_ble.c payload/source/codex_ble/ble_bonds.c
"$dir/test_codex_ble" "$dir/data"

# Big-endian proof: cross-build the same test for MIPS and run it under
# qemu-mips (user mode) when a qemu user emulator is on the PATH.
QEMU=""
for _c in qemu-mips qemu-mips-static; do
  command -v "$_c" >/dev/null 2>&1 && { QEMU="$_c"; break; }
done
ZIG=""
for _c in "${OFFICIAL_ZIG:-}" "$(command -v zig 2>/dev/null || true)"; do
  [ -n "$_c" ] && [ -x "$_c" ] && { ZIG="$_c"; break; }
done
if [ -n "$QEMU" ] && [ -n "$ZIG" ]; then
  "$ZIG" cc -target mips-linux-musleabi -Os -static \
    -I payload/source/codex_ble \
    -o "$dir/test_codex_ble_mips" \
    tools/codex-ble-test/test_codex_ble.c payload/source/codex_ble/ble_bonds.c
  mkdir -p "$dir/data-mips"
  "$QEMU" "$dir/test_codex_ble_mips" "$dir/data-mips"
  echo "codex_ble tests: qemu-mips (big-endian) ok"
else
  echo "codex_ble tests: qemu-mips not available; host run only"
fi
