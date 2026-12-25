#!/bin/sh
# Builds the Fire TV plugin worker for this host and runs its behaviour suite
# (tools/firetv/worker_test.py, against tools/firetv/fake_adb.py). No hub, no TV
# and no network traffic beyond loopback.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
bearssl=${BEARSSL:-$root/build/tmp/bearssl-0.6}
if [ ! -f "$bearssl/inc/bearssl.h" ]; then
  echo "firetv_worker_test: BearSSL 0.6 not found at $bearssl; set BEARSSL" >&2
  exit 2
fi
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT INT TERM
python3 - "$root/third_party/firetv-inject/inject.jar" "$out/firetv_jar.h" <<'PY'
import hashlib
import sys
from pathlib import Path

jar = Path(sys.argv[1]).read_bytes()
lines = ", ".join(str(b) for b in jar)
Path(sys.argv[2]).write_text(
    "#pragma once\n"
    f"static const unsigned char FIRETV_JAR[] = {{{lines}}};\n"
    f"#define FIRETV_JAR_LEN {len(jar)}\n"
    f'#define FIRETV_JAR_SHA256 "{hashlib.sha256(jar).hexdigest()}"\n'
)
PY
sdk="$root/payload/source/plugins/sdk"
# shellcheck disable=SC2046,SC2086
${CC:-cc} -std=gnu11 -O1 -g -Wall -Wextra -Wno-unused-function -Wno-unused-parameter -Wno-format-truncation \
  -I"$root/payload/source" -I"$bearssl/inc" -I"$bearssl/src" -I"$out" \
  -o "$out/firetv_worker" "$root/payload/source/firetv_worker.c" \
  "$sdk/worker_util.c" "$sdk/worker_json.c" "$sdk/worker_runtime.c" \
  $(find "$bearssl/src" -name '*.c' | LC_ALL=C sort)
python3 -I "$here/worker_test.py" --worker "$out/firetv_worker"
