#!/bin/sh
# package_harmony_shell.sh — deterministic production packaging for the
# flash-safe harmony shell embed (DEDUP_MIN class).
#
# Inputs   tools/webui-sim/public/  (validated sim UI — single source of truth)
# Outputs  payload/source/harmony_shell_assets.h   (embedded C arrays)
#          tools/webui-sim/build/                  (inspectable intermediates)
#
# What it does, in order:
#   1. bun build js/app.js  -> one minified IIFE  -> harmony-shell.js
#   2. bun bundling of an @import entry over tokens/app/remote/wizard/
#      devices/advanced-editor CSS -> one minified        -> harmony-shell.css
#   3. awk transform of index.html -> production HTML:
#        - Google Fonts preconnect/stylesheet stripped (hub is offline)
#        - one stylesheet (/assets/harmony-shell.css) + one classic script
#          (/assets/harmony-shell.js), no ES-module loading
#        - simulated-hub wording replaced or dropped (title, description,
#          the sim chip)
#        - HARMONY_SIM flag rewritten to false + HARMONY_PRODUCTION=true
#   4. gzip-9 of each of the three files as od/awk byte arrays into
#      harmony_shell_assets.h; codex_webui serves them with
#      Content-Encoding: gzip, harmony_index as the whole page (the shell has
#      no remote photo; only the legacy page still embeds one)
#
# The advanced editor (js/views/advanced-editor*.js) is part of the bundle:
# app.js imports it with import(), which bun inlines into the one IIFE.
# payload/web/activity-ui.* (activity_ui_assets.h, tools/embed_activity_ui.sh)
# are only the hub's legacy form-result page's.
#
# Determinism: no timestamps, stable inputs, bun --sourcemap=none.
# Same bun version + same inputs => byte-identical outputs (asserted by
# tools/harmony_shell_smoke.mjs).
#
# Run:  sh tools/package_harmony_shell.sh
# Bun:  discovered from $BUN or PATH; override with BUN=/path/to/bun
set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
REPO_ROOT=$(CDPATH= cd -- "$SCRIPT_DIR/.." && pwd)
# Git Bash on Windows: bun is a Windows program, so it and the @import lines
# it reads need drive-letter paths (D:/...), which the shell tools take too.
if command -v cygpath > /dev/null 2>&1; then
  REPO_ROOT=$(cygpath -m "$REPO_ROOT")
fi

BUN=${BUN:-$(command -v bun || true)}
if [ -z "$BUN" ] || [ ! -x "$BUN" ]; then
  echo "package_harmony_shell: bun not found (install bun or set BUN=/path/to/bun)" >&2
  exit 1
fi

SIM_PUBLIC="$REPO_ROOT/tools/webui-sim/public"
BUILD_DIR="$REPO_ROOT/tools/webui-sim/build"
OUT="$REPO_ROOT/payload/source/harmony_shell_assets.h"
TMP=$(mktemp -d)
if command -v cygpath > /dev/null 2>&1; then
  TMP=$(cygpath -m "$TMP")
fi
trap 'rm -rf "$TMP"' EXIT INT TERM

mkdir -p "$BUILD_DIR"

# -- 1. shell JS: bundle all ES modules into one minified IIFE --------------
"$BUN" build "$SIM_PUBLIC/js/app.js" \
  --target=browser --format=iife --minify --sourcemap=none \
  --outfile="$TMP/harmony-shell.js" >/dev/null 2>&1

# -- 2. shell CSS: concatenate via @import, minify --------------------------
: > "$TMP/shell-entry.css"
for css in \
  "$SIM_PUBLIC/css/tokens.css" \
  "$SIM_PUBLIC/css/app.css" \
  "$SIM_PUBLIC/css/remote.css" \
  "$SIM_PUBLIC/css/wizard.css" \
  "$SIM_PUBLIC/css/devices.css" \
  "$SIM_PUBLIC/css/advanced-editor.css"
do
  printf '@import "%s";\n' "$css" >> "$TMP/shell-entry.css"
done
"$BUN" build "$TMP/shell-entry.css" \
  --minify --sourcemap=none \
  --outfile="$TMP/harmony-shell.css" >/dev/null 2>&1

# -- 3. production HTML transform --------------------------------------------
# The awk rules are the whole transform; each pattern matches one literal
# line of tools/webui-sim/public/index.html. Anything unrecognized passes
# through untouched so the validated markup is preserved byte-for-byte.
awk '
  /fonts\.googleapis\.com|fonts\.gstatic\.com/ { next }
  /css\/app\.css|css\/remote\.css|css\/wizard\.css|css\/devices\.css/ { next }
  /css\/tokens\.css/ {
    print "  <link rel=\"stylesheet\" href=\"/assets/harmony-shell.css\">"
    next
  }
  /window\.HARMONY_SIM = true;/ {
    print "  <script>window.HARMONY_SIM=false;window.HARMONY_PRODUCTION=true;</script>"
    next
  }
  /Runtime flag: this page is the simulation/ {
    print "  <!-- Runtime flag: production shell served by codex_webui, fully offline. -->"
    next
  }
  /<script type="module" src="js\/app\.js"><\/script>/ {
    # defer: the shell is a classic (non-module) script in <head> and must
    # run after the body is parsed, exactly like the module it replaces.
    print "  <script src=\"/assets/harmony-shell.js\" defer></script>"
    next
  }
  /<title>Melodious/ {
    print "  <title>Melodious</title>"
    next
  }
  /Melodious: control a simulated Harmony hub/ {
    print "  <meta name=\"description\" content=\"Melodious: control your Harmony hub from your browser. Activities, remote and devices, fully offline.\">"
    next
  }
  /Simulated hub<\/span>/ { next }
  { print }
' "$SIM_PUBLIC/index.html" > "$TMP/index.html"

# -- 4. emit embedded C arrays ------------------------------------------------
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

gzip9 "$TMP/index.html" "$TMP/index.html.gz"
gzip9 "$TMP/harmony-shell.js" "$TMP/harmony-shell.js.gz"
gzip9 "$TMP/harmony-shell.css" "$TMP/harmony-shell.css.gz"

{
  printf '/* Generated by tools/package_harmony_shell.sh — do not edit. */\n'
  printf '#ifndef CODEX_HARMONY_SHELL_ASSETS_H\n'
  printf '#define CODEX_HARMONY_SHELL_ASSETS_H\n\n'
  emit_array harmony_index "$TMP/index.html.gz"
  emit_array harmony_shell_js "$TMP/harmony-shell.js.gz"
  emit_array harmony_shell_css "$TMP/harmony-shell.css.gz"
  printf '#endif\n'
} > "$OUT.tmp"
mv "$OUT.tmp" "$OUT"

cp "$TMP/harmony-shell.js" "$BUILD_DIR/harmony-shell.js"
cp "$TMP/harmony-shell.css" "$BUILD_DIR/harmony-shell.css"
cp "$TMP/index.html" "$BUILD_DIR/index.html"

echo "package_harmony_shell: wrote $OUT"
wc -c "$TMP/harmony-shell.js" "$TMP/harmony-shell.css" "$TMP/index.html" | awk '{print "  " $1 " B  " $2}'
