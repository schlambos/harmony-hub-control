#!/bin/sh
# hub-vm: run a list of matrix cells (tools/hub-vm/matrix.sh) one after
# another and append each CELL line to a results file.
#
#   sh tools/hub-vm/matrix-all.sh --vias "python ps1" --out results.txt
#       [--tree DIR] [--ssh-port N] [--web-port N] [--name NAME] [--cells "STATE[:MODE] ..."]
#
# python and ps1 probe the hub's port 8080 on 127.0.0.1, so only one of those
# cells can run at a time; desktop cells can run beside them on other ports.
set -u
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
VIAS="python ps1 desktop"
OUT=""
TREE=""
SSH_PORT=12231
WEB_PORT=8080
NAME=mx
CELLS="data1300 data-roomy data500 data280 data184 data106 ram32 hog ram32,hog cache-near cache-ota cache-fr db-foreign db-none half extender ng data1300:install data1300:reinstall"
while [ "$#" -gt 0 ]; do
    case $1 in
        --vias) VIAS=$2; shift 2 ;;
        --out) OUT=$2; shift 2 ;;
        --tree) TREE=$2; shift 2 ;;
        --ssh-port) SSH_PORT=$2; shift 2 ;;
        --web-port) WEB_PORT=$2; shift 2 ;;
        --name) NAME=$2; shift 2 ;;
        --cells) CELLS=$2; shift 2 ;;
        *) echo "usage: see the header of $0" >&2; exit 2 ;;
    esac
done
[ -n "$OUT" ] || { echo "--out is required" >&2; exit 2; }
for via in $VIAS; do
    for c in $CELLS; do
        state=${c%%:*}; mode=update
        case "$c" in *:*) mode=${c#*:} ;; esac
        set -- --state "$state" --via "$via" --mode "$mode" --name "$NAME" --ssh-port "$SSH_PORT" --web-port "$WEB_PORT"
        [ -n "$TREE" ] && set -- "$@" --tree "$TREE"
        line=$(sh "$HERE/matrix.sh" "$@" 2>&1 | grep '^CELL \|^SKIP' | tail -n 1)
        [ -n "$line" ] || line="CELL state=$state via=$via mode=$mode outcome=HARNESS-ERROR"
        echo "$line" >> "$OUT"
        cp "$HERE/work/$NAME/install.log" "$OUT.d.$via.$state.$mode.log" 2>/dev/null || true
    done
done
