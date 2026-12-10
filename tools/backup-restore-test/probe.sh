#!/bin/sh
# probe.sh <codex_webui.c> <bundle.json> [devices.json]: builds probe.c against
# that source and runs the checks the restore fixes are measured by.
set -e
src=$1; bundle=$2; devices=${3:-}
dir=$(mktemp -d /tmp/cbp.XXXXXX)
trap 'rm -rf "$dir"' EXIT
inc=$(dirname "$src")
${CC:-cc} -std=gnu99 -O1 -w -I "$inc" -I "$inc/webui" -I payload/source -I payload/source/webui -DPROBE_DIR="\"$dir/hub\"" -DWEBUI_SOURCE="\"$src\"" \
  -o "$dir/probe" "$(dirname "$0")/probe.c"
echo "== form path"; "$dir/probe" form "$bundle" 2>/dev/null
echo "== raw path";  "$dir/probe" raw "$bundle" 2>/dev/null
echo "== export";    "$dir/probe" export 2>/dev/null
[ -z "$devices" ] || { echo "== devices-only"; "$dir/probe" devices "$devices" 2>/dev/null; }
