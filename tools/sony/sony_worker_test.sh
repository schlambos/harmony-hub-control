#!/bin/sh
# Builds the Sony Bravia plugin worker for this host and runs its behaviour
# suite (tools/sony/worker_test.py, against tools/sony/fake_sony_tv.py). No
# hub, no TV and no network traffic beyond loopback (the fake binds
# 127.0.0.1:80, the Bravia HTTP port the worker dials, so run this as root
# or in a container).
#
# When the pinned Zig and a MIPS QEMU are around, the same suite also runs
# against the cross-built static MIPS worker under qemu-mips.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT INT TERM
${CC:-cc} -std=gnu11 -O1 -g -Wall -Wextra -Wno-unused-function -Wno-unused-parameter -Wno-format-truncation \
  -I"$root/payload/source" -o "$out/sony_worker" "$root/payload/source/sony_worker.c" \
  "$root/payload/source/plugins/sdk/worker_util.c" \
  "$root/payload/source/plugins/sdk/worker_json.c" \
  "$root/payload/source/plugins/sdk/worker_runtime.c" \
  "$root/payload/source/plugins/sdk/worker_http.c" \
  "$root/payload/source/plugins/sdk/worker_ssdp.c"
python3 -I "$here/worker_test.py" --worker "$out/sony_worker"

zig=${OFFICIAL_ZIG:-}
if [ -z "$zig" ]; then
  for cand in "$root"/build/toolchains/zig-*/zig "$root"/../toolchains/zig-*/zig \
              "$(command -v zig || true)"; do
    if [ -n "$cand" ] && [ -x "$cand" ]; then zig=$cand; break; fi
  done
fi
qemu=$(command -v qemu-mips-static || command -v qemu-mips || true)
if [ -n "$zig" ] && [ -n "$qemu" ]; then
  echo "sony_worker_test: running the suite again on the MIPS worker under $qemu"
  "$zig" cc -target mips-linux-musleabi -Os -static -s \
    -Wl,-T,"$root/build/discard-mips-pdr.ld" -ffunction-sections -fdata-sections \
    -Wl,--gc-sections -I"$root/payload/source" -o "$out/sony_worker_mips" "$root/payload/source/sony_worker.c" \
    "$root/payload/source/plugins/sdk/worker_util.c" \
    "$root/payload/source/plugins/sdk/worker_json.c" \
    "$root/payload/source/plugins/sdk/worker_runtime.c" \
    "$root/payload/source/plugins/sdk/worker_http.c" \
    "$root/payload/source/plugins/sdk/worker_ssdp.c"
  python3 - "$out/sony_worker_mips" "$qemu" "$out/sony_worker_mips_shim" <<'PY'
import sys
from pathlib import Path

mips, qemu, shim = sys.argv[1:4]
Path(shim).write_text(f'#!/bin/sh\nexec "{qemu}" "{mips}" "$@"\n')
PY
  chmod +x "$out/sony_worker_mips_shim"
  python3 -I "$here/worker_test.py" --worker "$out/sony_worker_mips_shim"
else
  echo "sony_worker_test: MIPS/QEMU rerun skipped (zig or qemu-mips not found)"
fi
