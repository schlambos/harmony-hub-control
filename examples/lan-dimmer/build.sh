#!/bin/sh
set -eu
repo=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
test "$#" -eq 1 || { echo "usage: $0 output.mpk" >&2; exit 2; }
tmp=$(mktemp -d "${TMPDIR:-/tmp}/lan-dimmer.XXXXXX")
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
"${ZIG:-zig}" cc -target mips-linux-musleabi -Os -static -s \
  -ffunction-sections -fdata-sections -Wl,--gc-sections \
  -DSEMANTIC_JSON_MAX_NODES=2048 -DSEMANTIC_JSON_MAX_DEPTH=16 \
  -o "$tmp/worker" "$repo/examples/lan-dimmer/worker.c" \
  "$repo/payload/source/plugins/wire.c" "$repo/payload/source/webui/semjson.c"
python3 - "$repo/tools/plugins/fixtures/lan-dimmer.json" "$tmp/worker" "$1" <<'PY'
from pathlib import Path
import struct
import sys

manifest = Path(sys.argv[1]).read_bytes()
worker = Path(sys.argv[2]).read_bytes()
Path(sys.argv[3]).write_bytes(b"MPK1" + struct.pack(">I", len(manifest)) + manifest + worker)
PY
