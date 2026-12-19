#!/bin/sh
# Builds the Roku plugin worker for this host and runs its behaviour suite
# (tools/roku/worker_test.py, against tools/roku/fake_roku.py). No hub, no
# Roku and no network traffic beyond loopback (the fake binds 127.0.0.1:8060,
# the ECP port the worker dials).
#
# When the pinned Zig and a MIPS QEMU are around, the same suite also runs
# against the cross-built static MIPS worker under qemu-mips-static.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT INT TERM
${CC:-cc} -std=gnu11 -O1 -g -Wall -Wextra -Wno-unused-function -Wno-unused-parameter -Wno-format-truncation \
  -I"$root/payload/source" -o "$out/roku_worker" "$root/payload/source/roku_worker.c" \
  "$root/payload/source/plugins/sdk/worker_util.c" \
  "$root/payload/source/plugins/sdk/worker_json.c" \
  "$root/payload/source/plugins/sdk/worker_runtime.c" \
  "$root/payload/source/plugins/sdk/worker_http.c" \
  "$root/payload/source/plugins/sdk/worker_ssdp.c"
python3 -I "$here/worker_test.py" --worker "$out/roku_worker"

zig=${OFFICIAL_ZIG:-$(command -v zig || true)}
qemu=$(command -v qemu-mips-static || command -v qemu-mips || true)
if [ -n "$zig" ] && [ -n "$qemu" ]; then
  echo "roku_worker_test: running the suite again on the MIPS worker under $qemu"
  "$zig" cc -target mips-linux-musleabi -Os -static -s \
    -Wl,-T,"$root/build/discard-mips-pdr.ld" -ffunction-sections -fdata-sections \
    -Wl,--gc-sections -I"$root/payload/source" -o "$out/roku_worker_mips" "$root/payload/source/roku_worker.c" \
    "$root/payload/source/plugins/sdk/worker_util.c" \
    "$root/payload/source/plugins/sdk/worker_json.c" \
    "$root/payload/source/plugins/sdk/worker_runtime.c" \
    "$root/payload/source/plugins/sdk/worker_http.c" \
    "$root/payload/source/plugins/sdk/worker_ssdp.c"
  printf '#!/bin/sh\nexec "%s" "$@"\n' "$qemu" > "$out/qemu_wrap.sh"
  chmod +x "$out/qemu_wrap.sh"
  # The harness spawns the worker through /bin/sh heredoc fd juggling; wrap
  # the binary path in a shim that execs it under QEMU.
  cp "$out/qemu_wrap.sh" "$out/roku_worker_mips_run"
  python3 - "$out/roku_worker_mips" "$qemu" "$out/roku_worker_mips_shim" <<'PY'
import sys
from pathlib import Path

mips, qemu, shim = sys.argv[1:4]
Path(shim).write_text(f'#!/bin/sh\nexec "{qemu}" "{mips}" "$@"\n')
PY
  chmod +x "$out/roku_worker_mips_shim"
  python3 -I "$here/worker_test.py" --worker "$out/roku_worker_mips_shim"
else
  echo "roku_worker_test: MIPS/QEMU rerun skipped (zig or qemu-mips not found)"
fi
