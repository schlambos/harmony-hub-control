#!/bin/sh
# Builds and runs tools/wol/wol_test.c: unit tests for codex_webui's
# Wake-on-LAN sender (payload/source/webui/wol.c). Zero packets are sent
# on the network.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT INT TERM
${CC:-cc} -std=gnu99 -O1 -g -w -I"$root/payload/source" -I"$root/payload/source/webui" \
  -o "$out/wol_test" "$here/wol_test.c"
"$out/wol_test"
