#!/bin/sh
# qemu_test.sh idle-rss, both halves:
#   as PID 1 of a disposable initramfs: stage stage-2 and the core pack on
#     mtd5, and leave a copy of this script on mtd4 as /idle-rss.sh;
#   "idle-rss.sh probe" on the booted hub: once Melodious is up and has idled
#     for five minutes, print every process three times, a minute apart, for
#     tools/ci/check_idle_budget.py --k6-log.
if [ "${1:-}" = probe ]; then
    sample() {
        up=$(cut -d. -f1 /proc/uptime)
        for p in /proc/[0-9]*; do
            cmd=$(tr '\000|' '  ' 2>/dev/null < "$p/cmdline")
            [ -n "$cmd" ] || continue    # a kernel thread, or gone already
            start=$(sed 's/^.*) //' "$p/stat" 2>/dev/null | cut -d' ' -f20)
            rss=$(sed -n 's/^VmRSS:[^0-9]*\([0-9]*\) kB/\1/p' "$p/status" 2>/dev/null)
            ppid=$(sed -n 's/^PPid:[^0-9]*//p' "$p/status" 2>/dev/null)
            echo "K6RSS|$1|${p#/proc/}|$ppid|$((up - ${start:-0} / 100))|$rss|$(readlink "$p/exe" 2>/dev/null)|$cmd"
        done
    }
    until grep -q 'codex init done' /var/volatile/codex-init.log 2>/dev/null; do sleep 2; done
    echo "K6HUB|$(uname -r)|$(sed -n 's/^MemTotal:[^0-9]*//p' /proc/meminfo)"
    # The setup gates of the programs that may be absent, as their starters read them.
    ble=off plugins=off
    grep -q '^ENABLED=1$' /data/codex/usb_ble_dongle.conf 2>/dev/null && ble=on
    [ -n "$(ls -A /data/codex/plugins/registry 2>/dev/null)" ] && plugins=on
    echo "K6GATE|ble|$ble"
    echo "K6GATE|plugins|$plugins"
    sleep 300; sample 1
    sleep 60; sample 2
    sleep 60; sample 3
    echo "RESULT idle_rss_done=OK"
    exit 0
fi

set -eu
export PATH=/bin BUSYBOX=/bin/busybox
mount -t proc proc /proc
mount -t sysfs sysfs /sys
mount -t devtmpfs dev /dev
for b in /fixture/stage2/*; do
    /fixture/k6-stage /fixture/stage-stage2.sh "$b"
done
PACK_NAME=core PACK_EXPECT="$(cat /fixture/expected-pack-id)" \
    /fixture/k6-stage /fixture/stage-pack.sh /fixture/packs/core.sqfs
mount -t jffs2 -o rw /dev/mtdblock4 /mnt/data
cp /init.real /mnt/data/upper/idle-rss.sh
umount /mnt/data
sync
echo "RESULT idle_rss_prep=OK"
while :; do sleep 60; done
