#!/bin/sh
# Builds the webOS plugin worker for this host and runs its behaviour suite
# (tools/webos/webos_smoke.py, through tools/webos/worker_hub.py) against the
# fake TV, plus the unit tests (tools/webos/wol_test.c). No hub, no TV and no
# network traffic beyond loopback.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
bearssl=${BEARSSL:-$root/build/tmp/bearssl-0.6}
if [ ! -f "$bearssl/inc/bearssl.h" ]; then
  echo "webos_worker_test: BearSSL 0.6 not found at $bearssl; set BEARSSL" >&2
  exit 2
fi
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT INT TERM
# shellcheck disable=SC2046,SC2086
${CC:-cc} -std=gnu11 -O1 -g -Wall -Wextra -Wno-unused-function -Wno-unused-parameter -Wno-format-truncation \
  -I"$root/payload/source" -I"$bearssl/inc" -I"$bearssl/src" -o "$out/webos_worker" "$root/payload/source/webos_worker.c" \
  "$root/payload/source/plugins/sdk/worker_util.c" \
  "$root/payload/source/plugins/sdk/worker_json.c" \
  "$root/payload/source/plugins/sdk/worker_runtime.c" \
  "$root/payload/source/plugins/sdk/worker_tls.c" \
  "$root/payload/source/plugins/sdk/worker_ws.c" \
  $(find "$bearssl/src" -name '*.c' | LC_ALL=C sort)
python3 -I "$here/webos_spike_test.py" --webos-worker "$out/webos_worker"
python3 -I "$here/webos_smoke.py" --webos-worker "$out/webos_worker"
