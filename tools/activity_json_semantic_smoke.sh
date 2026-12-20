#!/bin/sh
set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
REPO_ROOT=$(CDPATH= cd -- "$SCRIPT_DIR/.." && pwd)
TEST_DIR=$(mktemp -d "${TMPDIR:-/tmp}/harmony-json-semantic.XXXXXX")
trap 'rm -rf "$TEST_DIR"' EXIT HUP INT TERM

CC=${CC:-cc}
LIB_SOURCES=$(grep -v '/main\.c$' "$REPO_ROOT/payload/source/webui/SOURCES")
# shellcheck disable=SC2086
(
  cd "$REPO_ROOT"
  "$CC" -std=gnu99 -O2 \
      -I"$REPO_ROOT/payload/source" \
      -I"$REPO_ROOT/payload/source/webui" \
      "$REPO_ROOT/tools/semantic-selftest/test_semantic.c" \
      $LIB_SOURCES \
      -o "$TEST_DIR/activity-json-semantic-smoke"
)
"$TEST_DIR/activity-json-semantic-smoke"
