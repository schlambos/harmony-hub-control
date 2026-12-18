#!/bin/sh
# Build the Denon/Marantz + HEOS device plugin: payload/source/denon_worker.c
# (plain TCP, no TLS, so no BearSSL sources are linked), packed with its
# manifest as an MPK1 (docs/PLUGINS.md), and the stamp an update compares.
# The one place this recipe lives: tools/repin.sh and
# build/build_harmony_tools_kali.sh (the CI rebuild check) both run it.
#
#   OFFICIAL_ZIG=/path/to/zig PDR_LD=build/discard-mips-pdr.ld \
#     sh tools/plugins/build_denon_plugin.sh BEARSSL_DIR OUT.mpk
#
# BEARSSL_DIR is accepted (and must exist) so every first-party plugin
# build takes the same arguments; the Denon worker does not use it.
# OUT.mpk's stamp (its MD5, one line) is written beside it as OUT.stamp
# when OUT is under payload/plugins.
set -eu
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
REPO_ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)
test "$#" -eq 2 || { echo "usage: $0 BEARSSL_DIR OUT.mpk" >&2; exit 2; }
BEARSSL=$(CDPATH= cd -- "$1" && pwd)
OUT=$2
test -d "$BEARSSL" || { echo "BEARSSL_DIR is not a directory: $BEARSSL" >&2; exit 2; }
: "${OFFICIAL_ZIG:?OFFICIAL_ZIG must name the pinned Zig}"
PDR_LD=${PDR_LD:-$REPO_ROOT/build/discard-mips-pdr.ld}
TMP=$(mktemp -d "${TMPDIR:-/tmp}/denon-plugin.XXXXXX")
trap 'rm -rf "$TMP"' EXIT HUP INT TERM
# Built from the BearSSL folder's parent so its paths are relative; a
# single source file keeps the output the same everywhere.
(
  cd "$(dirname "$BEARSSL")"
  "$OFFICIAL_ZIG" cc -target mips-linux-musleabi -Os -static -s "-Wl,-T,$PDR_LD" \
    -ffunction-sections -fdata-sections -Wl,--gc-sections \
    -o "$TMP/worker" "$REPO_ROOT/payload/source/denon_worker.c"
)
python3 "$HERE/make_mpk.py" "$REPO_ROOT/payload/plugins/com.melodious.denon/manifest.json" "$TMP/worker" "$OUT" >/dev/null
echo "denon worker: $(wc -c < "$TMP/worker" | tr -d ' ') bytes, package: $(wc -c < "$OUT" | tr -d ' ') bytes"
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
