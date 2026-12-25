#!/bin/sh
# Builds the Apple TV plugin worker for this host and runs its behaviour
# suite (tools/appletv/worker_test.py, against tools/appletv/fake_appletv.py).
# No hub, no TV and no network traffic beyond loopback: the fake binds
# ephemeral loopback ports and the worker is told them with --control-port
# (production never passes args).
#
# When a MIPS QEMU is around, the same suite also runs against the
# cross-built static MIPS worker under qemu-mips(-static). The production
# jail proof is tools/appletv/jail_test.py (needs root; see its docstring).
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
bearssl=${BEARSSL:-$root/build/tmp/bearssl-0.6}
if [ ! -f "$bearssl/inc/bearssl.h" ]; then
  echo "appletv_worker_test: BearSSL 0.6 not found at $bearssl; set BEARSSL" >&2
  exit 2
fi
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT INT TERM
sdk="$root/payload/source/plugins/sdk"
# shellcheck disable=SC2046,SC2086
${CC:-cc} -std=gnu11 -O1 -g -Wall -Wextra -Wno-unused-function -Wno-unused-parameter -Wno-format-truncation \
  -I"$bearssl/inc" -I"$bearssl/src" -I"$root/third_party/monocypher" -I"$root/payload/source" \
  -o "$out/appletv_worker" "$root/payload/source/appletv_worker.c" \
  "$sdk/worker_util.c" "$sdk/worker_json.c" "$sdk/worker_runtime.c" \
  "$root/payload/source/appletv/appletv_proto.c" \
  "$root/payload/source/appletv/appletv_crypto.c" \
  "$root/payload/source/appletv/appletv_srp.c" \
  "$root/payload/source/appletv/appletv_airplay.c" \
  "$root/payload/source/appletv/appletv_mrp.c" \
  "$root/third_party/monocypher/monocypher.c" \
  "$root/third_party/monocypher/monocypher-ed25519.c" \
  $(find "$bearssl/src" -name '*.c' | LC_ALL=C sort)
python3 -I "$here/worker_test.py" --worker "$out/appletv_worker"

zig=${OFFICIAL_ZIG:-$(command -v zig || true)}
qemu=$(command -v qemu-mips-static || command -v qemu-mips || true)
if [ -n "$zig" ] && [ -n "$qemu" ]; then
  echo "appletv_worker_test: running the suite again on the MIPS worker under $qemu"
  "$zig" cc -target mips-linux-musleabi -Os -static -s \
    -Wl,-T,"$root/build/discard-mips-pdr.ld" -ffunction-sections -fdata-sections \
    -Wl,--gc-sections -I"$bearssl/inc" -I"$bearssl/src" \
    -I"$root/third_party/monocypher" -I"$root/payload/source" \
    -o "$out/appletv_worker_mips" "$root/payload/source/appletv_worker.c" \
    "$sdk/worker_util.c" "$sdk/worker_json.c" "$sdk/worker_runtime.c" \
    "$root/payload/source/appletv/appletv_proto.c" \
    "$root/payload/source/appletv/appletv_crypto.c" \
    "$root/payload/source/appletv/appletv_srp.c" \
    "$root/payload/source/appletv/appletv_airplay.c" \
    "$root/payload/source/appletv/appletv_mrp.c" \
    "$root/third_party/monocypher/monocypher.c" \
    "$root/third_party/monocypher/monocypher-ed25519.c" \
    $(find "$bearssl/src" -name '*.c' | LC_ALL=C sort)
  printf '#!/bin/sh\nexec "%s" "%s" "$@"\n' "$qemu" "$out/appletv_worker_mips" > "$out/appletv_worker_mips_shim"
  chmod +x "$out/appletv_worker_mips_shim"
  python3 -I "$here/worker_test.py" --worker "$out/appletv_worker_mips_shim"
else
  echo "appletv_worker_test: MIPS/QEMU rerun skipped (zig or qemu-mips not found)"
fi
