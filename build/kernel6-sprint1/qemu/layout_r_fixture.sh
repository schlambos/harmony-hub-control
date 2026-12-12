#!/bin/sh
# Disposable QEMU initramfs helper for qemu_test.sh layout-r.
# Runs as PID 1 in QEMU Malta with phram 16 MiB flash.
set -eu
export PATH=/bin BUSYBOX=/bin/busybox
mount -t proc proc /proc
mount -t sysfs sysfs /sys
mount -t devtmpfs dev /dev
mode=$(cat /fixture/mode)

find_mtd() {
    while IFS= read -r _l; do
        case "$_l" in mtd[0-9]*:*) ;; *) continue ;; esac
        _d=${_l%%:*}
        _n=${_l#*\"}
        _n=${_n%\"*}
        for _w in "$@"; do
            if [ "$_n" = "$_w" ]; then
                echo "${_d#mtd}"
                return 0
            fi
        done
    done < /proc/mtd
    return 1
}

report_store() { # $1 = label, $2 = mtd index
    mount -t jffs2 -o ro "/dev/mtdblock$2" /mnt/cache
    df -k /mnt/cache
    echo "RESULT lr_mtd5_${1}_used_kib=$(df -k /mnt/cache | awk 'NR == 2 { print $3 }')"
    echo "RESULT lr_mtd5_${1}_avail_kib=$(df -k /mnt/cache | awk 'NR == 2 { print $4 }')"
    umount /mnt/cache
}

case "$mode" in
    prep-hub2)
        data_idx=$(find_mtd data)
        store_idx=$(find_mtd store cache)
        mount -t jffs2 -o rw "/dev/mtdblock${data_idx}" /mnt/data
        # Unpack Hub 2's stock data/ contents into clean Layout R mtd4 (flat layout;
        # stage-2 /init will migrate to upper/ on boot 1).
        tar -xf /fixture/hub2-data.tar -C /mnt/data
        # Install Melodious payload on mtd4 so normal boot runs Melodious init.sh & services.
        mkdir -p /mnt/data/etc/init.d /mnt/data/usr/sbin /mnt/data/home/root/.ssh \
                 /mnt/data/etc/dropbear /mnt/data/data/codex/bin
        cp /fixture/payload/rcS.local /mnt/data/etc/init.d/rcS.local
        chmod 755 /mnt/data/etc/init.d/rcS.local
        for s in init.sh codex_breadcrumb.sh offline_egress_guard.sh hubd_service.sh \
                 usb_port_service.sh recovery_ap.sh; do
            cp "/fixture/payload/$s" "/mnt/data/data/codex/$s"
            chmod 755 "/mnt/data/data/codex/$s"
        done
        for b in dropbear dropbearkey; do
            cp "/fixture/payload/$b" "/mnt/data/usr/sbin/$b"
            chmod 755 "/mnt/data/usr/sbin/$b"
        done
        for b in dropbearmulti busybox-extra codex_webui plugin-service codex_ble; do
            cp "/fixture/payload/$b" "/mnt/data/data/codex/bin/$b"
            chmod 755 "/mnt/data/data/codex/bin/$b"
        done
        ln -sf dropbearmulti /mnt/data/data/codex/bin/dropbear
        ln -sf dropbearmulti /mnt/data/data/codex/bin/dropbearkey
        rm -f /mnt/data/etc/melodious-off
        # Generate Dropbear host key + client keypair for key-only recovery SSH proof.
        rm -f /mnt/data/etc/dropbear/dropbear_ed25519_host_key /mnt/data/.qemu-client-key
        /fixture/payload/dropbearmulti dropbearkey -t ed25519 \
            -f /mnt/data/etc/dropbear/dropbear_ed25519_host_key > /tmp/host-key
        /fixture/payload/dropbearmulti dropbearkey -t ed25519 \
            -f /mnt/data/.qemu-client-key > /tmp/client-key
        grep '^ssh-ed25519 ' /tmp/client-key > /mnt/data/home/root/.ssh/authorized_keys
        chmod 600 /mnt/data/home/root/.ssh/authorized_keys /mnt/data/.qemu-client-key \
                  /mnt/data/etc/dropbear/dropbear_ed25519_host_key
        # Plant marker for factory-reset proof (Proof 5).
        printf 'layout-r-factory-reset-marker\n' > /mnt/data/k6-factory-reset-marker
        sync
        umount /mnt/data
        echo "prep-hub2: mtd4 populated; staging mtd5 store..."

        # Stage Malta stage-2 + core.sqfs onto Layout R mtd5 ("store") using real tools.
        packid=$(cat /fixture/expected-pack-id)
        for b in /fixture/stage2/*; do
            /fixture/k6-stage /fixture/stage-stage2.sh "$b"
        done
        mount -t jffs2 -o ro "/dev/mtdblock${store_idx}" /mnt/cache
        df -k /mnt/cache
        umount /mnt/cache
        PACK_NAME=core PACK_EXPECT="$packid" \
            /fixture/k6-stage /fixture/stage-pack.sh /fixture/packs/core.sqfs
        sync
        echo "RESULT lr_prep_hub2=OK"
        ;;

    corrupt-stage2)
        store_idx=$(find_mtd store cache)
        mount -t jffs2 -o rw "/dev/mtdblock${store_idx}" /mnt/cache
        boot=/mnt/cache/kernel6/boot
        id=$(cat "$boot/active")
        printf '%0128d\n' 0 > "$boot/$id/kernel.uImage"
        rm -f "$boot/previous"
        sync
        umount /mnt/cache
        echo "RESULT lr_corrupt_stage2=OK"
        ;;

    missing-stage2)
        store_idx=$(find_mtd store cache)
        mount -t jffs2 -o rw "/dev/mtdblock${store_idx}" /mnt/cache
        rm -f /mnt/cache/kernel6/boot/active /mnt/cache/kernel6/boot/previous
        sync
        umount /mnt/cache
        echo "RESULT lr_missing_stage2=OK"
        ;;

    extract-hub1-data)
        data_idx=$(find_mtd data)
        mount -t jffs2 -o ro "/dev/mtdblock${data_idx}" /mnt/data
        df -k /mnt/data
        tar -cf /dev/sda -C /mnt/data .
        umount /mnt/data
        sync
        echo "RESULT lr_extract_hub1=OK"
        poweroff -f
        ;;

    budget-hub1)
        data_idx=$(find_mtd data)
        store_idx=$(find_mtd store cache)
        mount -t jffs2 -o rw "/dev/mtdblock${data_idx}" /mnt/data
        tar -xf /fixture/hub1-data.tar -C /mnt/data
        sync
        umount /mnt/data
        mount -t jffs2 -o ro "/dev/mtdblock${data_idx}" /mnt/data
        echo "=== Layout R mtd4 (full Hub 1 configuration) ==="
        df -k /mnt/data
        echo "RESULT hub1_lr_mtd4_total_kib=$(df -k /mnt/data | awk 'NR == 2 { print $2 }')"
        echo "RESULT hub1_lr_mtd4_used_kib=$(df -k /mnt/data | awk 'NR == 2 { print $3 }')"
        echo "RESULT hub1_lr_mtd4_avail_kib=$(df -k /mnt/data | awk 'NR == 2 { print $4 }')"
        umount /mnt/data

        echo "=== Layout R mtd5 (clean -> stage-2 norescue -> core.sqfs -> dongle.sqfs) ==="
        report_store clean "$store_idx"
        for b in /fixture/stage2/*; do
            /fixture/k6-stage /fixture/stage-stage2.sh "$b"
        done
        report_store after_stage2 "$store_idx"
        core_id=$(cat /fixture/expected-core-pack-id)
        dongle_id=$(cat /fixture/expected-dongle-pack-id)
        PACK_NAME=core PACK_EXPECT="$core_id" \
            /fixture/k6-stage /fixture/stage-pack.sh /fixture/packs/core.sqfs
        report_store after_core "$store_idx"
        if PACK_NAME=dongle PACK_TARGET=cache PACK_EXPECT="$dongle_id" \
            /fixture/k6-stage /fixture/stage-pack.sh /fixture/packs/dongle.sqfs; then
            echo "RESULT hub1_lr_dongle_on_store=OK"
        else
            echo "RESULT hub1_lr_dongle_on_store=REFUSED_BY_FLOOR"
        fi
        report_store with_dongle "$store_idx"
        echo "RESULT lr_budget_hub1=OK"
        ;;

    *)
        echo "unknown mode $mode" >&2
        exit 1
        ;;
esac

while :; do sleep 60; done
