#!/bin/sh
# Builds the Samsung plugin worker for this host and runs its behaviour suite
# (tools/samsung/samsung_smoke.py) against the fake TV. No hub, no TV and no
# network traffic beyond loopback.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
bearssl=${BEARSSL:-$root/build/tmp/bearssl-0.6}
if [ ! -f "$bearssl/inc/bearssl.h" ]; then
  echo "samsung_worker_test: BearSSL 0.6 not found at $bearssl; set BEARSSL" >&2
  exit 2
fi
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT INT TERM
sdk="$root/payload/source/plugins/sdk"
# shellcheck disable=SC2046,SC2086
${CC:-cc} -std=gnu11 -O1 -g -Wall -Wextra -Wno-unused-function -Wno-unused-parameter -Wno-format-truncation \
  -DWORKER_HTTP_TLS -DWORKER_WATCH_SLOTS=48 -I"$root/payload/source" -I"$bearssl/inc" -I"$bearssl/src" \
  -o "$out/samsung_worker" "$root/payload/source/samsung_worker.c" \
  "$sdk/worker_util.c" "$sdk/worker_json.c" "$sdk/worker_runtime.c" \
  "$sdk/worker_tls.c" "$sdk/worker_ws.c" "$sdk/worker_http.c" \
  $(find "$bearssl/src" -name '*.c' | LC_ALL=C sort)
python3 -I "$here/samsung_smoke.py" --samsung-worker "$out/samsung_worker"
