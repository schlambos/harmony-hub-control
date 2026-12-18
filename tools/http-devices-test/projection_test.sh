#!/bin/sh
# Build and run the HTTP manifest through the production row-command projection.
set -eu
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)
cd "$ROOT"
TMP=$(mktemp -d "${TMPDIR:-/tmp}/http-projection.XXXXXX")
trap 'rm -rf "$TMP"' EXIT HUP INT TERM
ELF_I=""
GC_LDFLAGS="-Wl,--gc-sections"
if [ "$(uname -s)" = Darwin ]; then
  ELF_I="-I$ROOT/tools/plugins/elf-shim"
  GC_LDFLAGS="-Wl,-dead_strip"
fi
# shellcheck disable=SC2086
${CC:-cc} -std=gnu99 -O1 -Wall -Wextra -Werror \
  -ffunction-sections -fdata-sections \
  -DSEMANTIC_JSON_MAX_NODES=2048 -DSEMANTIC_JSON_MAX_DEPTH=16 \
  $ELF_I -I payload/source -I payload/source/plugins -I payload/source/webui \
  -o "$TMP/projection-test" tools/http-devices-test/projection_test.c \
  payload/source/plugins/wire.c payload/source/webui/semjson.c \
  $GC_LDFLAGS
"$TMP/projection-test"
