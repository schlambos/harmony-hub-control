#!/bin/sh
# Runs as PID 1 in QEMU with a disposable copy of flash.
set -eu
export PATH=/bin BUSYBOX=/bin/busybox
mount -t proc proc /proc
mount -t sysfs sysfs /sys
mount -t devtmpfs dev /dev
mode=$(cat /fixture/mode)
sets=/mnt/cache/kernel6/sets

case "$mode" in
    stage|credentials|capacity)
        mount -t jffs2 -o ro /dev/mtdblock5 /mnt/cache
        echo 'mtd5 before staging:'
        df -k /mnt/cache
        umount /mnt/cache
        for set in /fixture/sets/*; do
            /fixture/k6-stage /fixture/stage-module-set.sh "$set"
        done
        if grep -q '/dev/mtdblock5 ' /proc/mounts; then
            echo 'Writable cache mount leaked from the stager' >&2
            exit 1
        fi
        if [ "$mode" = credentials ]; then
            /bin/sh /fixture/recovery_fixture.sh network-only
        fi
        ;;
    damage|mismatch|missing)
        mount -t jffs2 /dev/mtdblock5 /mnt/cache
        id=$(cat /fixture/expected-id)
        if [ "$mode" = missing ]; then
            rm -r /mnt/cache/kernel6
            test ! -e /mnt/cache/kernel6
        elif [ "$mode" = damage ]; then
            printf 'simulated damage\n' > "$sets/$id/wpa_supplicant"
        else
            for other in "$sets"/*; do
                [ "$other" = "$sets/$id" ] || break
            done
            cp "$other/SHA256SUMS" "$sets/$id/SHA256SUMS"
            rm "$sets/$id/wpa_supplicant"
            ln "$other/wpa_supplicant" "$sets/$id/wpa_supplicant"
            (cd "$sets/$id" && "$BUSYBOX" sha256sum -c SHA256SUMS)
        fi
        sync
        umount /mnt/cache
        ;;
    *) exit 1 ;;
esac

if [ "$mode" = capacity ]; then
    mount -t jffs2 -o ro /dev/mtdblock5 /mnt/cache
    first=
    for set in "$sets"/*; do
        (cd "$set" && "$BUSYBOX" sha256sum -c SHA256SUMS)
        inode=$("$BUSYBOX" stat -c '%i' "$set/overlay.ko")
        if [ -n "$first" ]; then
            test "$first" = "$inode"
            echo 'RESULT unchanged_modules_share_inodes=OK'
        fi
        first=$inode
    done
    echo 'mtd5 after staging both full sets:'
    df -k /mnt/cache
    umount /mnt/cache
    mount -t jffs2 /dev/mtdblock4 /mnt/data
    legacy=/mnt/data/upper/data/kernel6/6.18.65-harmony-k6s1e
    test -f "$legacy/load.list"
    test -x /mnt/data/upper/data/codex/bin/busybox-extra
    echo 'mtd4 before removing the legacy set:'
    df -k /mnt/data
    rm -r "$legacy"
    sync
    echo 'mtd4 after removing the legacy set:'
    df -k /mnt/data
    free=$(df -k /mnt/data | awk 'NR == 2 { print $4 }')
    test "$free" -ge 1536
    test -x /mnt/data/upper/data/codex/bin/busybox-extra
    umount /mnt/data
    echo 'RESULT data_has_1536_KiB_free=OK'
fi

echo 'RESULT cache_fixture=OK'
while :; do sleep 60; done
