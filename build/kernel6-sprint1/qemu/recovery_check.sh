#!/bin/sh
set -eu

case "$1" in
    network|cache|cache-missing|migration)
        if grep -q '^overlay ' /proc/mounts; then exit 1; fi
        test ! -e /data
        test ! -e /var/k6-restore-ready
        grep -q 'Melodious cannot be installed' /var/k6-data-unavailable
        if [ "$1" = network ]; then
            grep -q ' /mnt/mtd4 jffs2 ro' /proc/mounts
        else
            if [ "$1" = cache ] || [ "$1" = cache-missing ]; then
                test -s /var/k6-module-store-unavailable
            fi
            grep -q ' /mnt/mtd4 jffs2 rw' /proc/mounts
        fi
        if grep -q '/dev/mtdblock5 ' /proc/mounts; then exit 1; fi
        echo 'RESULT no_data_layer=OK'
        if [ "$1" = cache ] || [ "$1" = cache-missing ]; then
            # The Wi-Fi stack is modular; with no valid store it can only come from /rescue.
            for module in cfg80211 mac80211 mac80211_hwsim; do
                test -d "/sys/module/$module"
                test -f "/rescue/$module.ko"
            done
            echo 'RESULT rescue_modules=OK'
        fi
        if [ "$1" = cache-missing ]; then
            # Sprint 2 removed the ~531 KB embedded rescue supplicant to fit the flash budget;
            # when mtd5 has no staged set at all, recovery is explicitly serial-only and PID 1
            # stays alive cleanly without panicking.
            test ! -e /ram/wpa_supplicant
            echo 'RESULT recovery_serial_only=OK'
            exit 0
        fi
        /fixture/wpa-ap -B -Dnl80211 -iwlan1 -c/fixture/ap.conf
        /sbin/ifconfig wlan1 192.0.2.1 netmask 255.255.255.0 up
        /fixture/busybox udhcpd -f /fixture/udhcpd.conf &
        for n in $(/fixture/busybox seq 1 30); do
            /sbin/ifconfig ath0 | grep -q 'inet addr:192.0.2.10' && break
            sleep 2
        done
        /usr/sbin/wpa_cli -i ath0 status | grep '^wpa_state=COMPLETED$'
        grep -q 'ath0:' /proc/net/wireless
        echo 'RESULT recovery_wifi=OK'
        /sbin/ifconfig ath0 | grep 'inet addr:192.0.2.10'
        echo 'RESULT recovery_dhcp=OK'
        /fixture/dropbearmulti dbclient -y -y -i /mnt/mtd4/upper/.qemu-client-key \
            root@192.0.2.10 'test -f /var/k6-data-unavailable && echo RESULT recovery_ssh=OK'
        ;;
    planned|serial)
        test -f /var/k6-restore-ready
        if grep -q '^overlay ' /proc/mounts; then exit 1; fi
        if [ "$1" = serial ]; then test ! -e /ram/dropbear; fi
        cd /mnt/mtd4
        # A top-level collision must stop before anything is moved.
        if /init restore-stock-data; then exit 1; fi
        test "$(cat .qemu-collision)" = top
        test "$(cat upper/.qemu-collision)" = upper
        test -L upper/.qemu-dangling
        test -f upper/etc/.qemu-upper-file
        rm .qemu-collision
        # A nested collision inside an existing flat directory must also stop before anything moves.
        if /init restore-stock-data; then exit 1; fi
        test "$(cat etc/.qemu-nested-collision)" = nested-top
        test "$(cat upper/etc/.qemu-nested-collision)" = nested-upper
        test -f upper/etc/.qemu-upper-file
        rm etc/.qemu-nested-collision
        # Now restore recursively and verify idempotency on a second run.
        /init restore-stock-data
        /init restore-stock-data
        test ! -e upper
        test ! -e work
        test -s etc/wpa_supplicant.conf
        test -s home/root/.ssh/authorized_keys
        test "$(cat .qemu-collision)" = upper
        test "$(cat .qemu-resume)" = resume
        test "$(cat .qemu-already-flat)" = completed
        test -L .qemu-dangling
        # Recursive directory merge preserved both top-level and upper siblings + nested dirs.
        test "$(cat etc/.qemu-top-file)" = from-top
        test "$(cat etc/.qemu-upper-file)" = from-upper
        test "$(cat etc/nested/deep.txt)" = deep
        test "$(cat etc/.qemu-nested-collision)" = nested-upper
        # Overlayfs 0:0 whiteout translated to Unionfs .wh.<name>; zero char devices remain.
        test ! -e etc/.qemu-wh-target
        test -f etc/.wh..qemu-wh-target
        test -z "$(/fixture/busybox find /mnt/mtd4 -type c)"
        # Overlayfs trusted.overlay.opaque="y" translated to .wh.__dir_opaque and xattrs stripped.
        test -f etc/.qemu-opaque-dir/.wh.__dir_opaque
        test "$(cat etc/.qemu-opaque-dir/inside.txt)" = inside-opaque
        /fixture/xattr-check assert-clean /mnt/mtd4
        echo "RESULT restore_$1=OK"
        ;;
    *) exit 1 ;;
esac
