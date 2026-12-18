#!/bin/sh
# Build the Apple TV device plugin: payload/source/appletv_worker.c plus
# the AirPlay/MRP protocol sources under payload/source/appletv/, linked
# with BearSSL and the pinned Monocypher (third_party/monocypher, Ed25519
# only), then packed with its manifest as an MPK1 (docs/PLUGINS.md), and
# the stamp an update compares. The one place this recipe lives.
#
#   OFFICIAL_ZIG=/path/to/zig PDR_LD=build/discard-mips-pdr.ld \
#     sh tools/plugins/build_appletv_plugin.sh BEARSSL_DIR OUT.mpk
#
# BEARSSL_DIR is the extracted bearssl-0.6 folder. OUT.mpk's stamp (its MD5,
# one line) is written beside it as OUT.stamp when OUT is under
# payload/plugins.
set -eu
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
REPO_ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)
test "$#" -eq 2 || { echo "usage: $0 BEARSSL_DIR OUT.mpk" >&2; exit 2; }
BEARSSL=$(CDPATH= cd -- "$1" && pwd)
OUT=$2
: "${OFFICIAL_ZIG:?OFFICIAL_ZIG must name the pinned Zig}"
PDR_LD=${PDR_LD:-$REPO_ROOT/build/discard-mips-pdr.ld}
TMP=$(mktemp -d "${TMPDIR:-/tmp}/appletv-plugin.XXXXXX")
trap 'rm -rf "$TMP"' EXIT HUP INT TERM
(
  # Built from the BearSSL folder's parent so its paths are relative; the
  # sorted file list keeps the link order, and so the output, the same
  # everywhere.
  cd "$(dirname "$BEARSSL")"
  name=$(basename "$BEARSSL")
  # shellcheck disable=SC2046
  "$OFFICIAL_ZIG" cc -target mips-linux-musleabi -Os -static -s "-Wl,-T,$PDR_LD" \
    -ffunction-sections -fdata-sections -Wl,--gc-sections \
    -I"$name/inc" -I"$name/src" \
    -I"$REPO_ROOT/third_party/monocypher" -I"$REPO_ROOT/payload/source" \
    -o "$TMP/worker" "$REPO_ROOT/payload/source/appletv_worker.c" \
    "$REPO_ROOT/payload/source/appletv/appletv_proto.c" \
    "$REPO_ROOT/payload/source/appletv/appletv_crypto.c" \
    "$REPO_ROOT/payload/source/appletv/appletv_srp.c" \
    "$REPO_ROOT/payload/source/appletv/appletv_airplay.c" \
    "$REPO_ROOT/payload/source/appletv/appletv_mrp.c" \
    "$REPO_ROOT/third_party/monocypher/monocypher.c" \
    "$REPO_ROOT/third_party/monocypher/monocypher-ed25519.c" \
    $(find "$name/src" -name '*.c' | LC_ALL=C sort)
)
python3 "$HERE/make_mpk.py" "$REPO_ROOT/payload/plugins/com.melodious.appletv/manifest.json" "$TMP/worker" "$OUT" >/dev/null
echo "appletv worker: $(wc -c < "$TMP/worker" | tr -d ' ') bytes, package: $(wc -c < "$OUT" | tr -d ' ') bytes"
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
