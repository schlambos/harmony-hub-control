#!/bin/sh
set -eu

case "$1" in
    network)
        ! grep -q '^overlay ' /proc/mounts
        test ! -e /data
        test ! -e /var/k6-restore-ready
        grep -q 'Persistent data is not writable' /var/k6-data-unavailable
        grep -q ' /mnt/mtd4 jffs2 ro' /proc/mounts
        echo 'RESULT no_data_layer=OK'
        /fixture/wpa-ap -B -Dnl80211 -iwlan1 -c/fixture/ap.conf
        for n in 1 2 3 4 5 6 7 8 9 10; do
            /usr/sbin/wpa_cli -i ath0 status | grep -q '^wpa_state=COMPLETED$' && break
            sleep 2
        done
        /usr/sbin/wpa_cli -i ath0 status | grep '^wpa_state=COMPLETED$'
        grep -q 'ath0:' /proc/net/wireless
        echo 'RESULT recovery_wifi=OK'
        /fixture/dropbearmulti dbclient -y -y -i /mnt/mtd4/upper/.qemu-client-key \
            root@127.0.0.1 'test -f /var/k6-data-unavailable && echo RESULT recovery_ssh=OK'
        ;;
    planned|serial)
        test -f /var/k6-restore-ready
        ! grep -q '^overlay ' /proc/mounts
        if [ "$1" = serial ]; then test ! -e /ram/dropbear; fi
        cd /mnt/mtd4
        # A true collision must stop before anything is moved.
        if /init restore-stock-data; then exit 1; fi
        test "$(cat .qemu-collision)" = top
        test "$(cat upper/.qemu-collision)" = upper
        test -L upper/.qemu-dangling
        rm .qemu-collision
        /init restore-stock-data
        /init restore-stock-data
        test ! -e upper
        test ! -e work
        test -s etc/wpa_supplicant.conf
        test -s home/root/.ssh/authorized_keys
        test -f data/kernel6/6.18.65-harmony-k6s1e/wpa_supplicant
        test "$(cat .qemu-collision)" = upper
        test "$(cat .qemu-resume)" = resume
        test "$(cat .qemu-already-flat)" = completed
        test -L .qemu-dangling
        echo "RESULT restore_$1=OK"
        ;;
    *) exit 1 ;;
esac
