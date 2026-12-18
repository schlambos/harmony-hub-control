#!/bin/sh
# Host row-command tests, plus the fixture MPK and old-hub gate when the
# pinned MIPS compiler is supplied as OFFICIAL_ZIG.
set -eu
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
REPO_ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)
cd "$REPO_ROOT"
TMP=$(mktemp -d "${TMPDIR:-/tmp}/melodious-row-commands.XXXXXX")
trap 'rm -rf "$TMP"' EXIT HUP INT TERM

ELF_I=""
GC_LDFLAGS="-Wl,--gc-sections"
if [ "$(uname -s)" = Darwin ]; then
  ELF_I="-I$REPO_ROOT/tools/plugins/elf-shim"
  GC_LDFLAGS="-Wl,-dead_strip"
fi

build_validator() {
  # shellcheck disable=SC2086
  ${CC:-cc} -std=gnu99 -O1 -w -ffunction-sections -fdata-sections \
    -DSEMANTIC_JSON_MAX_NODES=2048 -DSEMANTIC_JSON_MAX_DEPTH=16 "$@" \
    $ELF_I -I payload/source -I payload/source/plugins -I payload/source/webui \
    -o "$TMP/validator" tools/plugins/mpk_validate.c \
    payload/source/plugins/wire.c payload/source/webui/semjson.c \
    $GC_LDFLAGS
}

# shellcheck disable=SC2086
${CC:-cc} -std=gnu99 -O1 -w -ffunction-sections -fdata-sections \
  -DSEMANTIC_JSON_MAX_NODES=2048 -DSEMANTIC_JSON_MAX_DEPTH=16 \
  -DTEST_DIR="\"$TMP/commit\"" \
  $ELF_I -I payload/source -I payload/source/plugins -I payload/source/webui \
  -o "$TMP/row-commands-test" tools/plugins/row_commands_test.c \
  payload/source/plugins/wire.c payload/source/webui/semjson.c \
  $GC_LDFLAGS
"$TMP/row-commands-test"

if [ -z "${OFFICIAL_ZIG:-}" ]; then
  echo "SKIP fixture MPK gate: set OFFICIAL_ZIG to the pinned Zig 0.16.0"
  exit 0
fi

"$OFFICIAL_ZIG" cc -target mips-linux-musleabi -Os -static -s \
  -o "$TMP/fixture-worker" tools/plugins/fixture_worker.c
"$OFFICIAL_ZIG" cc -target mips-linux-musleabi -Os -static -s -DFIXTURE_NO_HELLO=1 \
  -o "$TMP/fixture-no-hello" tools/plugins/fixture_worker.c
python3 tools/plugins/make_test_packages.py "$TMP"
sh tools/plugins/validate_mpks.sh "$TMP/valid.mpk" "$TMP/row-commands.mpk"

build_validator -DPLUGIN_PROTOCOL_MAX_MINOR=1
"$TMP/validator" "$TMP/valid.mpk"
if "$TMP/validator" "$TMP/row-commands.mpk" >"$TMP/old-hub.out" 2>&1; then
  echo "old-hub gate accepted a minor-2 row manifest" >&2
  exit 1
fi
grep -q 'bad_manifest' "$TMP/old-hub.out"
echo "old-hub gate: minor-2 row manifest refused with bad_manifest"
