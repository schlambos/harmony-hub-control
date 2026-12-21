#!/bin/sh
# Recovery console check; no dependency on the running hub or its Wi-Fi.
set -eu
raw=/mnt/mtd4
if [ "$1" = "upperwh_raw" ]; then
    test ! -e "$raw/upper/etc/.wh.motd"
    test -c "$raw/upper/etc/motd"
    test ! -e "$raw/upper/etc/default/.wh.__dir_opaque"
    test "$(cat "$raw/upper/etc/default/custom")" = 'opaque-only'
    test ! -e "$raw/upper/opt/.wh.gone"
    test -c "$raw/upper/opt/gone"
    /fixture/xattr-check assert-val "$raw/upper/etc/default" trusted.overlay.opaque y
    /fixture/busybox sync
    echo "RESULT migration_upperwh_raw=OK"
    exit 0
fi

marker=/var/k6-data-migration
test -s "$marker"
test -s /var/k6-data-unavailable
if grep -q '^overlay ' /proc/mounts; then exit 1; fi

case "$1" in
    collision)
        grep -F '/data/resources/MapList.json' "$marker"
        grep -F '/data/resources/tree' "$marker"
        test "$(cat "$raw/data/resources/MapList.json")" = 'flat map'
        test "$(cat "$raw/upper/data/resources/MapList.json")" = 'upper map'
        test "$(cat "$raw/upper/data/resources/unique")" = 'flat-only sibling'
        test "$(cat "$raw/upper/data/resources/alias")" = 'torn rename'
        test ! -e "$raw/data/resources/alias"
        # Use the same hwsim AP, DHCP and Dropbear check as the recovery gate.
        /bin/sh /fixture/check.sh migration
        /init resolve-data-conflicts
        test ! -e "$raw/data"
        archive="$raw/upper/.k6-flat-conflicts.1/data/resources"
        test "$(cat "$archive/MapList.json")" = 'flat map'
        test "$(cat "$archive/tree/child")" = 'inside flat directory'
        test "$(cat "$raw/upper/data/resources/MapList.json")" = 'upper map'
        test "$(cat "$raw/upper/data/resources/tree")" = 'upper leaf'
        ;;
    floor)
        grep -i 'free' "$marker"
        test "$(cat "$raw/data/resources/unique")" = 'flat-only sibling'
        test ! -e "$raw/upper/data/resources/unique"
        ;;
    *) exit 1 ;;
esac
/fixture/busybox sync
echo "RESULT migration_$1=OK"
