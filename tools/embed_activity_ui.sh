#!/bin/sh
set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
REPO_ROOT=$(CDPATH= cd -- "$SCRIPT_DIR/.." && pwd)
OUT="$REPO_ROOT/payload/source/activity_ui_assets.h"
TMP="$OUT.tmp"
GZ=$(mktemp -d)
trap 'rm -rf "$GZ"' EXIT INT TERM

BUN=${BUN:-$(command -v bun || true)}
if [ -z "$BUN" ] || [ ! -x "$BUN" ]; then
  echo "embed_activity_ui: bun not found (install bun or set BUN=/path/to/bun)" >&2
  exit 1
fi

# The arrays hold gzip-9 streams, served with Content-Encoding: gzip; *_len is
# the compressed byte count (Content-Length exact). The pinned bun compresses
# them: libdeflate writes no name, time or host OS into the gzip header, so
# the same inputs give the same header bytes on every platform.
gzip9() {
  "$BUN" -e 'const fs = require("fs"); fs.writeFileSync(process.argv[2], Bun.gzipSync(fs.readFileSync(process.argv[1]), { level: 9, library: "libdeflate" }));' "$1" "$2"
}

emit_array() {
  name=$1
  file=$2
  length=$(wc -c < "$file" | tr -d ' ')
  printf 'static const unsigned char %s[] = {\n' "$name"
  od -An -v -t u1 "$file" | awk '
    {
      for (i = 1; i <= NF; i++) {
        printf "0x%02x,", $i
        column++
        if (column == 16) {
          printf "\n"
          column = 0
        }
      }
    }
    END {
      if (column != 0) printf "\n"
    }
  '
  printf '};\nstatic const unsigned int %s_len = %s;\n\n' "$name" "$length"
}

gzip9 "$REPO_ROOT/payload/web/activity-ui.css" "$GZ/activity-ui.css.gz"
gzip9 "$REPO_ROOT/payload/web/activity-ui.js" "$GZ/activity-ui.js.gz"

{
  printf '#ifndef CODEX_ACTIVITY_UI_ASSETS_H\n'
  printf '#define CODEX_ACTIVITY_UI_ASSETS_H\n\n'
  emit_array activity_ui_css "$GZ/activity-ui.css.gz"
  emit_array activity_ui_js "$GZ/activity-ui.js.gz"
  printf '#endif\n'
} > "$TMP"

mv "$TMP" "$OUT"

# Regenerate the harmony shell embed (production HTML/JS/CSS arrays) so all
# embedded-asset generation happens before any compile step that calls this.
sh "$SCRIPT_DIR/package_harmony_shell.sh"
