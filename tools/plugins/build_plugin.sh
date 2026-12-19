#!/bin/sh
# Build a device-plugin worker against payload/source/plugins/sdk/, pack it with
# its manifest as an MPK1 (docs/PLUGINS.md), and write the MD5 .stamp when the
# output lives under payload/plugins/. The one place this recipe lives:
# tools/repin.sh and build/build_harmony_tools_kali.sh both run it.
#
#   OFFICIAL_ZIG=/path/to/zig PDR_LD=build/discard-mips-pdr.ld \
#     sh tools/plugins/build_plugin.sh <plugin-dir-name> <worker.c> [--bearssl] [--http] [--ssdp] OUT.mpk [EXTRA_SRCS...]
#
# Optional SDK modules:
#   --bearssl  link BearSSL 0.6 (BEARSSL_DIR / BEARSSL, default build/tmp/bearssl-0.6)
#              plus worker_tls.c and worker_ws.c (and -DWORKER_HTTP_TLS when --http is set).
#   --http     link worker_http.c.
#   --ssdp     link worker_ssdp.c.
#   --watch-slots N  compile the runtime with N fd watch slots (default 24)
set -eu
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
REPO_ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)

test "$#" -ge 3 || {
  echo "usage: $0 <plugin-dir-name> <worker.c> [--bearssl] [--http] [--ssdp] [--watch-slots N] OUT.mpk [EXTRA_SRCS...]" >&2
  exit 2
}

PLUGIN=$(basename -- "$1")
WORKER_SRC=$2
shift 2

USE_BEARSSL=0
USE_HTTP=0
USE_SSDP=0
SDK_CFLAGS=""
while [ "$#" -gt 0 ]; do
  case "$1" in
    --bearssl) USE_BEARSSL=1; shift ;;
    --http) USE_HTTP=1; shift ;;
    --ssdp) USE_SSDP=1; shift ;;
    --watch-slots)
      [ "$#" -ge 2 ] || { echo "--watch-slots needs a number" >&2; exit 2; }
      SDK_CFLAGS="$SDK_CFLAGS -DWORKER_WATCH_SLOTS=$2"
      shift 2
      ;;
    *) break ;;
  esac
done

test "$#" -ge 1 || {
  echo "usage: $0 <plugin-dir-name> <worker.c> [--bearssl] [--http] [--ssdp] [--watch-slots N] OUT.mpk [EXTRA_SRCS...]" >&2
  exit 2
}

OUT=$1
shift

case "$WORKER_SRC" in
  /*) ;;
  *) WORKER_SRC="$REPO_ROOT/$WORKER_SRC" ;;
esac

MANIFEST="$REPO_ROOT/payload/plugins/$PLUGIN/manifest.json"
test -f "$MANIFEST" || { echo "error: manifest not found: $MANIFEST" >&2; exit 2; }
test -f "$WORKER_SRC" || { echo "error: worker source not found: $WORKER_SRC" >&2; exit 2; }

: "${OFFICIAL_ZIG:?OFFICIAL_ZIG must name the pinned Zig}"
PDR_LD=${PDR_LD:-$REPO_ROOT/build/discard-mips-pdr.ld}
SDK_DIR="$REPO_ROOT/payload/source/plugins/sdk"

EXTRA=""
for s in "$@"; do
  case "$s" in
    /*) EXTRA="$EXTRA $s" ;;
    *) EXTRA="$EXTRA $REPO_ROOT/$s" ;;
  esac
done

TMP=$(mktemp -d "${TMPDIR:-/tmp}/plugin-build.XXXXXX")
trap 'rm -rf "$TMP"' EXIT HUP INT TERM

SDK_SRCS="$SDK_DIR/worker_util.c $SDK_DIR/worker_json.c $SDK_DIR/worker_runtime.c"
if [ "$USE_HTTP" -eq 1 ]; then
  SDK_SRCS="$SDK_SRCS $SDK_DIR/worker_http.c"
fi
if [ "$USE_SSDP" -eq 1 ]; then
  SDK_SRCS="$SDK_SRCS $SDK_DIR/worker_ssdp.c"
fi

if [ "$USE_BEARSSL" -eq 1 ]; then
  BEARSSL_PATH=${BEARSSL_DIR:-${BEARSSL:-$REPO_ROOT/build/tmp/bearssl-0.6}}
  BEARSSL=$(CDPATH= cd -- "$BEARSSL_PATH" && pwd)
  SDK_SRCS="$SDK_SRCS $SDK_DIR/worker_tls.c $SDK_DIR/worker_ws.c"
  if [ "$USE_HTTP" -eq 1 ]; then
    SDK_CFLAGS="$SDK_CFLAGS -DWORKER_HTTP_TLS"
  fi
  (
    # Built from the BearSSL folder's parent so its paths are relative; the
    # sorted file list keeps the link order, and so the output, identical.
    cd "$(dirname "$BEARSSL")"
    name=$(basename "$BEARSSL")
    # shellcheck disable=SC2046,SC2086
    "$OFFICIAL_ZIG" cc -target mips-linux-musleabi -Os -flto -static -s "-Wl,-T,$PDR_LD" \
      -ffunction-sections -fdata-sections -Wl,--gc-sections $SDK_CFLAGS \
      -I"$REPO_ROOT/payload/source" -I"$name/inc" -I"$name/src" \
      -o "$TMP/worker" "$WORKER_SRC" $SDK_SRCS $EXTRA \
      $(find "$name/src" -name '*.c' | LC_ALL=C sort)
  )
else
  # shellcheck disable=SC2086
  "$OFFICIAL_ZIG" cc -target mips-linux-musleabi -Os -flto -static -s "-Wl,-T,$PDR_LD" \
    -ffunction-sections -fdata-sections -Wl,--gc-sections $SDK_CFLAGS \
    -I"$REPO_ROOT/payload/source" \
    -o "$TMP/worker" "$WORKER_SRC" $SDK_SRCS $EXTRA
fi

python3 "$HERE/make_mpk.py" "$MANIFEST" "$TMP/worker" "$OUT" >/dev/null
echo "$PLUGIN worker: $(wc -c < "$TMP/worker" | tr -d ' ') bytes, package: $(wc -c < "$OUT" | tr -d ' ') bytes"
case "$OUT" in
  *payload/plugins/*.mpk)
    python3 - "$OUT" <<'PY'
import hashlib
import sys
from pathlib import Path

package = Path(sys.argv[1])
package.with_suffix(".stamp").write_text(hashlib.md5(package.read_bytes()).hexdigest() + "\n")
PY
    ;;
esac
