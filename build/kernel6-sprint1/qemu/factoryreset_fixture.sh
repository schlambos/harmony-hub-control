#!/bin/sh
# Runs as PID 1 in QEMU with a disposable copy of flash: prepares the one-slot hub state for
# qemu_test.sh factoryreset. Everything here runs the real staging tools under k6-stage's
# private namespace, exactly as on the hub.
set -eu
export PATH=/bin BUSYBOX=/bin/busybox
mount -t proc proc /proc
mount -t sysfs sysfs /sys
mount -t devtmpfs dev /dev

# A normal one-slot hub: the module set and the stage-2 kernel on mtd5, and a marker on
# mtd4 that the factory reset must erase.
for s in /fixture/sets/*; do
    /fixture/k6-stage /fixture/stage-module-set.sh "$s"
done
for b in /fixture/stage2/*; do
    /fixture/k6-stage /fixture/stage-stage2.sh "$b"
done
mount -t jffs2 -o rw /dev/mtdblock4 /mnt/data
printf 'planted before the factory reset\n' > /mnt/data/k6-factory-reset-marker
sync
umount /mnt/data

echo "RESULT factoryreset_fixture=OK"
while :; do sleep 60; done
