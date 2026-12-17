#!/bin/sh
# Build com.melodious.wii: the jail-safe Wii Remote worker and its manifest as
# an MPK1, plus the MD5 stamp used by bundled-plugin updates. Credit for the
# protocol behaviour: mohnen, PR #608, nickbits1024/esp32-wii-controller and
# rnconrad/WiimoteEmulator (see payload/source/wii_tables.c and docs/WII_POWER.md).
#
#   OFFICIAL_ZIG=/path/to/zig PDR_LD=build/discard-mips-pdr.ld \
#     sh tools/plugins/build_wii_plugin.sh BEARSSL_DIR OUT.mpk
#
# BEARSSL_DIR keeps the other plugin recipes' signature; Bluetooth Classic uses
# no TLS. No radio or hub is contacted by this build.
set -eu
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
REPO_ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)
test "$#" -eq 2 || { echo "usage: $0 BEARSSL_DIR OUT.mpk" >&2; exit 2; }
OUT=$2
: "${OFFICIAL_ZIG:?OFFICIAL_ZIG must name the pinned Zig}"
PDR_LD=${PDR_LD:-$REPO_ROOT/build/discard-mips-pdr.ld}
TMP=$(mktemp -d "${TMPDIR:-/tmp}/wii-plugin.XXXXXX")
trap 'rm -rf "$TMP"' EXIT HUP INT TERM
"$OFFICIAL_ZIG" cc -target mips-linux-musleabi -std=gnu11 -Os -static -s \
  "-Wl,-T,$PDR_LD" -ffunction-sections -fdata-sections -Wl,--gc-sections \
  -DSEMANTIC_JSON_MAX_NODES=2048 -DSEMANTIC_JSON_MAX_DEPTH=16 \
  -I "$REPO_ROOT/payload/source" -I "$REPO_ROOT/payload/source/plugins" \
  -I "$REPO_ROOT/payload/source/webui" \
  -o "$TMP/worker" \
  "$REPO_ROOT/payload/source/wii_worker.c" \
  "$REPO_ROOT/payload/source/wii_radio.c" \
  "$REPO_ROOT/payload/source/wii_linux.c" \
  "$REPO_ROOT/payload/source/wii_tables.c" \
  "$REPO_ROOT/payload/source/wii_store.c" \
  "$REPO_ROOT/payload/source/plugins/wire.c" \
  "$REPO_ROOT/payload/source/webui/semjson.c"
python3 "$HERE/make_mpk.py" "$REPO_ROOT/payload/plugins/com.melodious.wii/manifest.json" "$TMP/worker" "$OUT" >/dev/null
echo "wii worker: $(wc -c < "$TMP/worker" | tr -d ' ') bytes, package: $(wc -c < "$OUT" | tr -d ' ') bytes"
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
