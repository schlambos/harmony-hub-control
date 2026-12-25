#!/bin/sh
# Build a device-plugin worker against payload/source/plugins/sdk/ and pack it
# with its manifest as an MPK1 (docs/PLUGINS.md) for the plugin repository.
# Melodious releases do not include the output. EXTRA_SRCS are linked in, and
# their own folders are searched for headers.
#
#   OFFICIAL_ZIG=/path/to/zig PDR_LD=build/discard-mips-pdr.ld \
#     sh tools/plugins/build_plugin.sh <plugin-dir-name> <worker.c> [--bearssl] [--http] [--ssdp] OUT.mpk [EXTRA_SRCS...]
#
# --embed NAME=FILE puts a file inside the worker: it writes NAME.h, which defines
# NAME[], NAME_LEN and NAME_SHA256 in upper case.
#
# Optional SDK modules:
#   --bearssl  link BearSSL 0.6 (BEARSSL_DIR / BEARSSL, default build/tmp/bearssl-0.6)
#              plus worker_tls.c and worker_ws.c (and -DWORKER_HTTP_TLS when --http is set).
#   --http     link worker_http.c.
#   --ssdp     link worker_ssdp.c.
#   --watch-slots N  compile the runtime with N fd watch slots (default 24)
#   --minor N  speak plugin protocol 1.N and require it (default: 1.1, or 1.0 if the hub is older)
set -eu
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
REPO_ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)

test "$#" -ge 3 || {
  echo "usage: $0 <plugin-dir-name> <worker.c> [--bearssl] [--http] [--ssdp] [--watch-slots N] [--minor N] OUT.mpk [EXTRA_SRCS...]" >&2
  exit 2
}

PLUGIN=$(basename -- "$1")
WORKER_SRC=$2
shift 2

USE_BEARSSL=0
USE_HTTP=0
USE_SSDP=0
SDK_CFLAGS=""
EMBED=""
while [ "$#" -gt 0 ]; do
  case "$1" in
    --bearssl) USE_BEARSSL=1; shift ;;
    --http) USE_HTTP=1; shift ;;
    --ssdp) USE_SSDP=1; shift ;;
    --embed)
      [ "$#" -ge 2 ] || { echo "--embed needs NAME=FILE" >&2; exit 2; }
      EMBED=$2
      shift 2
      ;;
    --watch-slots)
      [ "$#" -ge 2 ] || { echo "--watch-slots needs a number" >&2; exit 2; }
      SDK_CFLAGS="$SDK_CFLAGS -DWORKER_WATCH_SLOTS=$2"
      shift 2
      ;;
    --minor)
      [ "$#" -ge 2 ] || { echo "--minor needs a number" >&2; exit 2; }
      SDK_CFLAGS="$SDK_CFLAGS -DWORKER_PROTOCOL_MINOR=$2"
      shift 2
      ;;
    *) break ;;
  esac
done

test "$#" -ge 1 || {
  echo "usage: $0 <plugin-dir-name> <worker.c> [--bearssl] [--http] [--ssdp] [--watch-slots N] [--minor N] OUT.mpk [EXTRA_SRCS...]" >&2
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
    /*) ;;
    *) s="$REPO_ROOT/$s" ;;
  esac
  EXTRA="$EXTRA -I$(dirname "$s") $s"
done

TMP=$(mktemp -d "${TMPDIR:-/tmp}/plugin-build.XXXXXX")
trap 'rm -rf "$TMP"' EXIT HUP INT TERM

if [ -n "$EMBED" ]; then
  EMBED_FILE=${EMBED#*=}
  case "$EMBED_FILE" in
    /*) ;;
    *) EMBED_FILE="$REPO_ROOT/$EMBED_FILE" ;;
  esac
  test -f "$EMBED_FILE" || { echo "error: file to embed not found: $EMBED_FILE" >&2; exit 2; }
  python3 - "$EMBED_FILE" "$TMP/${EMBED%%=*}.h" <<'PY'
import hashlib
import sys
from pathlib import Path

data, header = Path(sys.argv[1]).read_bytes(), Path(sys.argv[2])
name = header.stem.upper()
header.write_text(
    f"static const unsigned char {name}[] = {{{', '.join(map(str, data))}}};\n"
    f"#define {name}_LEN {len(data)}\n"
    f'#define {name}_SHA256 "{hashlib.sha256(data).hexdigest()}"\n'
)
PY
  SDK_CFLAGS="$SDK_CFLAGS -I$TMP"
fi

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
