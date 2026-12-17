#!/bin/sh
# Host build of the Apple TV protocol primitives plus their unit tests
# (RFC 5054-shape SRP, RFC 8032 Ed25519, AEAD, bplist, protobuf, framing).
# No hub, no TV, loopback only. Set BEARSSL to a BearSSL 0.6 tree.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
bearssl=${BEARSSL:-$root/build/tmp/bearssl-0.6}
if [ ! -f "$bearssl/inc/bearssl.h" ]; then
  echo "appletv_proto_test: BearSSL 0.6 not found at $bearssl; set BEARSSL" >&2
  exit 2
fi
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT INT TERM
# shellcheck disable=SC2046
${CC:-cc} -std=gnu11 -O1 -g -Wall -Wextra -Wno-unused-function -Wno-unused-parameter \
  -Wno-format-truncation -I"$bearssl/inc" -I"$bearssl/src" \
  -I"$root/third_party/monocypher" -I"$root/payload/source" \
  -o "$out/proto_test" "$here/proto_test.c" \
  "$root/payload/source/appletv/appletv_proto.c" \
  "$root/payload/source/appletv/appletv_crypto.c" \
  "$root/payload/source/appletv/appletv_srp.c" \
  "$root/third_party/monocypher/monocypher.c" \
  "$root/third_party/monocypher/monocypher-ed25519.c" \
  $(find "$bearssl/src" -name '*.c' | LC_ALL=C sort)
"$out/proto_test"