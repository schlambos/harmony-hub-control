#!/bin/sh
# Wrapper around tools/plugins/build_plugin.sh for the LG webOS TV device plugin.
set -eu
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
test "$#" -eq 2 || { echo "usage: $0 BEARSSL_DIR OUT.mpk" >&2; exit 2; }
BEARSSL_DIR=$1 exec sh "$HERE/build_plugin.sh" com.melodious.webos payload/source/webos_worker.c --bearssl "$2"
