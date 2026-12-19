#!/bin/sh
# Builds the Enigma2 plugin worker for this host and runs its behaviour suite
# (tools/enigma2/worker_test.py, against tools/enigma2/fake_openwebif.py over
# HTTP and HTTPS). No hub, no receiver and no network traffic beyond loopback.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
bearssl=${BEARSSL:-$root/build/tmp/bearssl-0.6}
if [ ! -f "$bearssl/inc/bearssl.h" ]; then
  echo "enigma2_worker_test: BearSSL 0.6 not found at $bearssl; set BEARSSL" >&2
  exit 2
fi
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT INT TERM
# shellcheck disable=SC2046,SC2086
${CC:-cc} -std=gnu11 -O1 -g -Wall -Wextra -Wno-unused-function -Wno-unused-parameter -Wno-format-truncation \
  -DWORKER_HTTP_TLS -I"$root/payload/source" -I"$bearssl/inc" -I"$bearssl/src" \
  -o "$out/enigma2_worker" "$root/payload/source/enigma2_worker.c" \
  "$root/payload/source/plugins/sdk/worker_util.c" \
  "$root/payload/source/plugins/sdk/worker_json.c" \
  "$root/payload/source/plugins/sdk/worker_runtime.c" \
  "$root/payload/source/plugins/sdk/worker_tls.c" \
  "$root/payload/source/plugins/sdk/worker_http.c" \
  $(find "$bearssl/src" -name '*.c' | LC_ALL=C sort)
python3 -I "$here/worker_test.py" --worker "$out/enigma2_worker"
