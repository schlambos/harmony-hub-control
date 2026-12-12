#!/bin/sh
# The MPK gate: every shipped plugin package must pass the production
# plugin-service's install-time validation (read_package() in
# payload/source/plugins/package.c, the check behind --inspect), so a
# manifest the real hub would refuse cannot merge. This caught the
# Android TV plugin, whose camelCase state IDs passed its own tests but
# not plugin_id_valid().
#
# Builds a small host harness (tools/plugins/mpk_validate.c) from the
# production validation sources with the host compiler -- the same
# sources and limits as tools/plugins/build_test_service.sh, minus the
# test-only switch -- then validates each MPK. With no arguments it
# validates every payload/plugins/*.mpk; arguments name MPKs to check
# instead. Exits nonzero if any package is rejected, or if there is
# nothing to check.
set -u

HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
REPO_ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)
cd "$REPO_ROOT"

TMP=$(mktemp -d "${TMPDIR:-/tmp}/melodious-mpk-gate.XXXXXX") || exit 1
trap 'rm -rf "$TMP"' EXIT HUP INT TERM

# macOS's SDK has no <elf.h>; the shim carries the constants package.c
# names. Linux uses the system header.
ELF_I=""
GC_LDFLAGS="-Wl,--gc-sections"
if [ "$(uname -s)" = Darwin ]; then
  ELF_I="-I$REPO_ROOT/tools/plugins/elf-shim"
  GC_LDFLAGS="-Wl,-dead_strip"
fi

# shellcheck disable=SC2086
if ! ${CC:-cc} -std=gnu99 -O1 -w -ffunction-sections -fdata-sections \
      -DSEMANTIC_JSON_MAX_NODES=2048 -DSEMANTIC_JSON_MAX_DEPTH=16 \
      $ELF_I -I payload/source -I payload/source/plugins -I payload/source/webui \
      -o "$TMP/mpk-validate" tools/plugins/mpk_validate.c \
      payload/source/plugins/wire.c payload/source/webui/semjson.c \
      $GC_LDFLAGS; then
  echo "mpk-gate: host harness build failed" >&2
  exit 1
fi

if [ "$#" -gt 0 ]; then
  MPKS="$*"
else
  MPKS=$(ls payload/plugins/*.mpk 2>/dev/null)
fi
if [ -z "$MPKS" ]; then
  echo "mpk-gate: no MPKs to validate" >&2
  exit 1
fi

failed=""
for mpk in $MPKS; do
  if ! "$TMP/mpk-validate" "$mpk"; then
    failed="$failed $mpk"
  fi
done
if [ -n "$failed" ]; then
  echo "mpk-gate: production validation rejected:$failed" >&2
  exit 1
fi
echo "mpk-gate: every package passes production validation"
