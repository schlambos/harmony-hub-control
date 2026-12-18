#!/bin/sh
# Builds and runs tools/webos/wol_test.c: unit tests for the webOS plugin
# worker's MAC validation, SSRF guard, discrete PowerOn honesty and brokered
# Wake-on-LAN request. Zero packets are sent on the network.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
bearssl=${BEARSSL:-$root/build/tmp/bearssl-0.6}
if [ ! -f "$bearssl/inc/bearssl.h" ]; then
  echo "wol_test: BearSSL 0.6 not found at $bearssl; set BEARSSL" >&2
  exit 2
fi
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT INT TERM
# shellcheck disable=SC2046,SC2086
${CC:-cc} -std=gnu11 -O1 -g -Wall -Wextra -Wno-unused-function -Wno-unused-parameter -Wno-format-truncation \
  -I"$root/payload/source" -I"$bearssl/inc" -I"$bearssl/src" -o "$out/wol_test" "$here/wol_test.c" \
  "$root/payload/source/plugins/sdk/worker_util.c" \
  "$root/payload/source/plugins/sdk/worker_json.c" \
  "$root/payload/source/plugins/sdk/worker_runtime.c" \
  "$root/payload/source/plugins/sdk/worker_tls.c" \
  "$root/payload/source/plugins/sdk/worker_ws.c" \
  $(find "$bearssl/src" -name '*.c' | LC_ALL=C sort)
"$out/wol_test"
