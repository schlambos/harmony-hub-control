#!/bin/sh
# Builds the Xbox plugin worker for this host and runs its behaviour suite
# (tools/xbox/worker_test.py, against the fake console in tools/xbox/fake_xbox.py).
# No hub, no console and no network traffic beyond loopback (plus the worker's
# own broadcast discovery packets, which the fake also hears).
#
# With QEMU_MIPS set to a qemu-mips binary, the same suite also runs against
# the MIPS worker extracted from the built MPK.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT INT TERM
# shellcheck disable=SC2046,SC2086
${CC:-cc} -std=gnu11 -O1 -g -Wall -Wextra -Wno-unused-function -Wno-unused-parameter -Wno-format-truncation \
  -I"$root/payload/source" -o "$out/xbox_worker" "$root/payload/source/xbox_worker.c" \
  "$root/payload/source/plugins/sdk/worker_util.c" \
  "$root/payload/source/plugins/sdk/worker_json.c" \
  "$root/payload/source/plugins/sdk/worker_runtime.c"
python3 -I "$here/worker_test.py" --worker "$out/xbox_worker"
if [ -n "${QEMU_MIPS:-}" ]; then
  : "${OFFICIAL_ZIG:?OFFICIAL_ZIG must name the pinned Zig}"
  OFFICIAL_ZIG="$OFFICIAL_ZIG" sh "$root/tools/plugins/build_xbox_plugin.sh" unused "$out/xbox.mpk"
  python3 - "$out/xbox.mpk" "$out/xbox_worker_mips" <<'PY'
import struct
import sys
from pathlib import Path

data = Path(sys.argv[1]).read_bytes()
assert data[:4] == b"MPK1"
(mlen,) = struct.unpack(">I", data[4:8])
Path(sys.argv[2]).write_bytes(data[8 + mlen:])
PY
  chmod +x "$out/xbox_worker_mips"
  printf '#!/bin/sh\nexec "%s" "$@"\n' "$QEMU_MIPS" > "$out/qemu_wrap.sh"
  chmod +x "$out/qemu_wrap.sh"
  # The harness execs the worker path directly; point it at a wrapper script
  # that runs the MIPS binary under QEMU.
  python3 - "$out" "$QEMU_MIPS" <<'PY'
import os
import sys

out, qemu = sys.argv[1], sys.argv[2]
with open(os.path.join(out, "xbox_worker_qemu"), "w") as f:
    f.write(f'#!/bin/sh\nexec "{qemu}" "{out}/xbox_worker_mips" "$@"\n')
os.chmod(os.path.join(out, "xbox_worker_qemu"), 0o755)
PY
  python3 -I "$here/worker_test.py" --worker "$out/xbox_worker_qemu"
fi
