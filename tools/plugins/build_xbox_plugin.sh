#!/bin/sh
# Build the Xbox device plugin: payload/source/xbox_worker.c, packed with its
# manifest as an MPK1 (docs/PLUGINS.md), and the stamp an update compares. The
# one place this recipe lives: tools/repin.sh and
# build/build_harmony_tools_kali.sh (the CI rebuild check) both run it.
#
#   OFFICIAL_ZIG=/path/to/zig PDR_LD=build/discard-mips-pdr.ld \
#     sh tools/plugins/build_xbox_plugin.sh BEARSSL_DIR OUT.mpk
#
# BEARSSL_DIR keeps the other plugins' signature; the Xbox worker speaks
# plaintext UDP and links no TLS library, so the directory is unused.
# OUT.mpk's stamp (its MD5, one line) is written beside it as OUT.stamp when
# OUT is under payload/plugins.
set -eu
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
REPO_ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)
test "$#" -eq 2 || { echo "usage: $0 BEARSSL_DIR OUT.mpk" >&2; exit 2; }
OUT=$2
: "${OFFICIAL_ZIG:?OFFICIAL_ZIG must name the pinned Zig}"
PDR_LD=${PDR_LD:-$REPO_ROOT/build/discard-mips-pdr.ld}
TMP=$(mktemp -d "${TMPDIR:-/tmp}/xbox-plugin.XXXXXX")
trap 'rm -rf "$TMP"' EXIT HUP INT TERM
# shellcheck disable=SC2046
"$OFFICIAL_ZIG" cc -target mips-linux-musleabi -Os -static -s "-Wl,-T,$PDR_LD" \
  -ffunction-sections -fdata-sections -Wl,--gc-sections \
  -o "$TMP/worker" "$REPO_ROOT/payload/source/xbox_worker.c"
python3 "$HERE/make_mpk.py" "$REPO_ROOT/payload/plugins/com.melodious.xbox/manifest.json" "$TMP/worker" "$OUT" >/dev/null
echo "xbox worker: $(wc -c < "$TMP/worker" | tr -d ' ') bytes, package: $(wc -c < "$OUT" | tr -d ' ') bytes"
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
