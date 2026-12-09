#!/bin/sh
# PID 1 in QEMU, stock mtdparts with data and cache read-only (as Hub 2's ce123215 device tree).
# stage: a mismatched mtd-rw must refuse; the matching one unlocks mtd5 only; stage a set.
# verify: a fresh boot (no module) checks the staged set read-only.
set -eu
export PATH=/bin
mount -t proc proc /proc
mount -t sysfs sysfs /sys
mount -t devtmpfs dev /dev
mkdir -p /tmp
flags() {
    for n in 0 1 2 3 4 5 6; do printf 'mtd%s=%s ' "$n" "$(cat /sys/class/mtd/mtd$n/flags)"; done
}
writable() { [ $(( $(cat /sys/class/mtd/mtd$1/flags) & 0x400 )) -ne 0 ]; }
id=$(cat /fixture/expected-id)
case "$(cat /fixture/mode)" in
    stage)
        before=$(flags)
        echo "flags before: $before"
        ! writable 5
        if /fixture/k6-insmod /fixture/mtd-rw-corrupt.ko; then exit 1; fi
        dmesg | grep 'mtd-rw: get_mtd_device at 0x.* differs'
        test "$(flags)" = "$before"
        echo 'RESULT mismatch_refused=OK'
        /fixture/k6-insmod /fixture/mtd-rw.ko
        dmesg | grep 'mtd-rw: kernel code matches'
        dmesg | grep 'mtd-rw: mtd5 (cache): writable until the next reboot'
        after=$(flags)
        echo "flags after:  $after"
        for n in 0 1 2 3 4 6; do
            test "$(cat /sys/class/mtd/mtd$n/flags)" = "$(echo "$before" | sed "s/.*mtd$n=\([^ ]*\).*/\1/")"
        done
        writable 5
        echo 'RESULT only_mtd5_unlocked=OK'
        # Stage as on Hub 2: the stock root's BusyBox 1.13 ash runs the stager, with the
        # hub's busybox-extra (no sha256sum -c).
        r=/mnt/root
        mount -t squashfs -o ro /dev/mtdblock3 "$r"
        mount -t tmpfs tmpfs "$r/var/volatile"
        mkdir "$r/var/volatile/tmp"
        mount -t proc proc "$r/proc"
        mount -t sysfs sysfs "$r/sys"
        mount -t devtmpfs dev "$r/dev"
        mount -t tmpfs tmpfs "$r/mnt"
        cp -a /fixture/. "$r/mnt/"
        mkdir -p "$r/mnt/bad"
        cp -a "/fixture/sets/$id" "$r/mnt/bad/$id"
        printf 'X' | dd of="$r/mnt/bad/$id/mac80211.ko" bs=1 seek=100 conv=notrunc 2>/dev/null
        stage() {
            chroot "$r" /bin/sh -c "BUSYBOX=/mnt/busybox-extra exec /mnt/k6-stage /mnt/stage-module-set.sh $1"
        }
        chroot "$r" /bin/sh -c 'echo "stager shell: $(/bin/busybox 2>&1 | sed -n 1p)"'
        cache=$(md5sum /dev/mtd5 | cut -d ' ' -f1)
        if stage "/mnt/bad/$id"; then exit 1; fi
        test "$(md5sum /dev/mtd5 | cut -d ' ' -f1)" = "$cache"
        echo 'RESULT corrupt_input_refused=OK'
        stage "/mnt/sets/$id"
        echo 'RESULT staged_under_mtd_rw=OK'
        ;;
    verify)
        ! writable 5
        mount -t jffs2 -o ro /dev/mtdblock5 /mnt/cache
        test "$(busybox sha256sum "/mnt/cache/kernel6/sets/$id/SHA256SUMS" | cut -d ' ' -f1)" = "$id"
        (cd "/mnt/cache/kernel6/sets/$id" && busybox sha256sum -c SHA256SUMS)
        umount /mnt/cache
        echo 'RESULT readonly_reverify=OK'
        ;;
    *) exit 1 ;;
esac
echo 'RESULT mtd_rw_fixture=OK'
while :; do sleep 60; done
