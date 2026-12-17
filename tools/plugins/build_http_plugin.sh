#!/bin/sh
# Build the generic HTTP device plugin: payload/source/http_worker.c (plain
# HTTP/1.1 over TCP, no TLS), packed with its manifest as an MPK1 and stamped.
# tools/repin.sh and build/build_harmony_tools_kali.sh both run this recipe.
#
#   OFFICIAL_ZIG=/path/to/zig PDR_LD=build/discard-mips-pdr.ld \
#     sh tools/plugins/build_http_plugin.sh BEARSSL_DIR OUT.mpk
#
# BEARSSL_DIR keeps the first-party plugin build signature but is not linked.
# OUT.mpk's MD5 stamp is written beside it when OUT is under payload/plugins.
set -eu
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
REPO_ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)
test "$#" -eq 2 || { echo "usage: $0 BEARSSL_DIR OUT.mpk" >&2; exit 2; }
BEARSSL=$(CDPATH= cd -- "$1" && pwd)
OUT=$2
test -d "$BEARSSL" || { echo "BEARSSL_DIR is not a directory: $BEARSSL" >&2; exit 2; }
: "${OFFICIAL_ZIG:?OFFICIAL_ZIG must name the pinned Zig}"
PDR_LD=${PDR_LD:-$REPO_ROOT/build/discard-mips-pdr.ld}
TMP=$(mktemp -d "${TMPDIR:-/tmp}/http-plugin.XXXXXX")
trap 'rm -rf "$TMP"' EXIT HUP INT TERM
(
  cd "$(dirname "$BEARSSL")"
  "$OFFICIAL_ZIG" cc -target mips-linux-musleabi -Os -static -s "-Wl,-T,$PDR_LD" \
    -ffunction-sections -fdata-sections -Wl,--gc-sections \
    -o "$TMP/worker" "$REPO_ROOT/payload/source/http_worker.c"
)
python3 "$HERE/make_mpk.py" "$REPO_ROOT/payload/plugins/com.melodious.http/manifest.json" "$TMP/worker" "$OUT" >/dev/null
echo "http worker: $(wc -c < "$TMP/worker" | tr -d ' ') bytes, package: $(wc -c < "$OUT" | tr -d ' ') bytes"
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
