#!/bin/sh
# Wrapper around tools/plugins/build_plugin.sh for the Xbox device plugin.
set -eu
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
test "$#" -eq 2 || { echo "usage: $0 BEARSSL_DIR OUT.mpk" >&2; exit 2; }
exec sh "$HERE/build_plugin.sh" com.melodious.xbox payload/source/xbox_worker.c "$2"
