#!/bin/sh
# Runs as PID 1 in QEMU with a disposable copy of flash: prepares the mtd5/mtd4 state for
# qemu_test.sh factoryreset and pack. Everything here runs the real staging tools under
# k6-stage's private namespace, exactly as on the hub.
set -eu
export PATH=/bin BUSYBOX=/bin/busybox
mount -t proc proc /proc
mount -t sysfs sysfs /sys
mount -t devtmpfs dev /dev
mode=$(cat /fixture/mode)
packid=$(cat /fixture/expected-pack-id)
donglepackid=$(cat /fixture/expected-dongle-pack-id 2>/dev/null || echo "")

stage_sets() {
    for s in /fixture/sets/*; do
        /fixture/k6-stage /fixture/stage-module-set.sh "$s"
    done
}
stage_stage2() {
    for b in /fixture/stage2/*; do
        /fixture/k6-stage /fixture/stage-stage2.sh "$b"
    done
}
stage_pack() {
    PACK_NAME=core PACK_EXPECT="$packid" /fixture/k6-stage /fixture/stage-pack.sh /fixture/packs/core.sqfs
}
stage_dongle_pack() { # $1 = target (cache|data)
    PACK_NAME=dongle PACK_TARGET="$1" PACK_EXPECT="$donglepackid" \
        /fixture/k6-stage /fixture/stage-pack.sh /fixture/packs/dongle.sqfs
}

case "$mode" in
    reset-prep)
        # A normal one-slot hub: module set + stage-2 on mtd5, and a marker on mtd4 that
        # the factory reset must erase.
        stage_sets
        stage_stage2
        mount -t jffs2 -o rw /dev/mtdblock4 /mnt/data
        printf 'planted before the factory reset\n' > /mnt/data/k6-factory-reset-marker
        sync
        umount /mnt/data
        ;;
    pack-good)
        # Packs only: no extracted module set on mtd5 at all, so a boot proves the pack path.
        stage_stage2
        stage_pack
        ;;
    pack-missing)
        stage_stage2
        ;;
    pack-corrupt)
        stage_stage2
        stage_pack
        mount -t jffs2 /dev/mtdblock5 /mnt/cache
        pack=/mnt/cache/kernel6/packs/$packid/core.sqfs
        size=$(wc -c < "$pack")
        # No conv=notrunc: the slim BusyBox dd has FEATURE_DD_IBS_OBS off and rejects conv=.
        # Plain seek truncates and writes at offset size/2, which corrupts core.sqfs.
        printf '\377' | dd of="$pack" bs=1 seek=$((size / 2)) 2>/dev/null
        sync
        umount /mnt/cache
        ;;
    pack-wrongid)
        # An internally valid SquashFS pack from another build, at this build's path.
        stage_stage2
        mount -t jffs2 /dev/mtdblock5 /mnt/cache
        mkdir -p "/mnt/cache/kernel6/packs/$packid"
        cp /fixture/packs/foreign.sqfs "/mnt/cache/kernel6/packs/$packid/core.sqfs"
        sync
        umount /mnt/cache
        ;;
    budget)
        # The real mtd5 store: stage-2 + core.sqfs + dongle.sqfs together, as the review's
        # "store_sqfs_xz128_norescue_in_jffs2" configuration. Measured on a clean store, and
        # reported after each step: the dongle pack may be refused by the mtd5 floor, which
        # is a measurement, not a failure.
        report() { # $1 = label
            mount -t jffs2 -o ro /dev/mtdblock5 /mnt/cache
            df -k /mnt/cache
            echo "RESULT mtd5_${1}_used_kib=$(df -k /mnt/cache | awk 'NR == 2 { print $3 }')"
            echo "RESULT mtd5_${1}_avail_kib=$(df -k /mnt/cache | awk 'NR == 2 { print $4 }')"
            umount /mnt/cache
        }
        mount -t jffs2 /dev/mtdblock5 /mnt/cache
        rm -rf /mnt/cache/* 2>/dev/null || true
        sync
        umount /mnt/cache
        report clean
        stage_stage2
        report after_stage2
        stage_pack
        report after_core
        stage_dongle_pack cache || echo "RESULT dongle_on_cache=REFUSED_BY_FLOOR"
        report with_dongle
        ;;
    hub1)
        # A full Hub 1 configuration on mtd4, as flashed (read-only measurement).
        mount -t jffs2 -o ro /dev/mtdblock4 /mnt/data
        echo "Hub 1 mtd4 as flashed:"
        df -k /mnt/data
        echo "RESULT hub1_mtd4_used_kib=$(df -k /mnt/data | awk 'NR == 2 { print $3 }')"
        echo "RESULT hub1_mtd4_avail_kib=$(df -k /mnt/data | awk 'NR == 2 { print $4 }')"
        umount /mnt/data
        ;;
    hub1-dongle)
        # The dongle pack staged on mtd4 (the #432 --target data location), with the gate.
        stage_dongle_pack data ||
            echo "RESULT hub1_dongle_on_mtd4=REFUSED_BY_FLOOR"
        mount -t jffs2 -o ro /dev/mtdblock4 /mnt/data
        echo "Hub 1 mtd4 after the dongle pack:"
        df -k /mnt/data
        echo "RESULT hub1_mtd4_avail_after_dongle_kib=$(df -k /mnt/data | awk 'NR == 2 { print $4 }')"
        umount /mnt/data
        ;;
    *) echo "unknown mode $mode" >&2; exit 1 ;;
esac

echo "RESULT pack_fixture=OK"
while :; do sleep 60; done
