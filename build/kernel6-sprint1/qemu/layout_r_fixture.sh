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

report_data() { # $1 = wave label; mtd4 must be mounted at /mnt/data
    echo "=== Layout R mtd4 (full Hub 1 configuration, wave $1) ==="
    df -k /mnt/data
    echo "RESULT hub1_lr_mtd4_total_${1}_kib=$(df -k /mnt/data | awk 'NR == 2 { print $2 }')"
    echo "RESULT hub1_lr_mtd4_used_${1}_kib=$(df -k /mnt/data | awk 'NR == 2 { print $3 }')"
    echo "RESULT hub1_lr_mtd4_avail_${1}_kib=$(df -k /mnt/data | awk 'NR == 2 { print $4 }')"
}

install_plugins() { # $1 = wave label, $2 = package dir (absent or empty: nothing to do)
    [ -d "$2" ] || return 0
    for p in "$2"/*.mpk; do
        [ -f "$p" ] || continue
        id=$(basename "$p" .mpk)
        mkdir -p "/mnt/data/data/codex/plugins/$id/1"
        cp "$p" "/mnt/data/data/codex/plugins/$id/1/pkg.mpk"
    done
    echo "RESULT hub1_lr_plugins_${1}=$(ls "$2"/*.mpk 2>/dev/null | wc -l)"
    return 0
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
        for b in dropbearmulti codex_webui plugin-service codex_ble melodious-usbd; do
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

    corrupt-core)
        store_idx=$(find_mtd store cache)
        mount -t jffs2 -o rw "/dev/mtdblock${store_idx}" /mnt/cache
        for pack in /mnt/cache/kernel6/packs/*/core.sqfs; do
            # Damage the pack in place (BusyBox dd has no conv=notrunc, so
            # this also truncates: the staged SHA-256 no longer matches).
            printf 'X' | dd of="$pack" bs=1 seek=2048 count=1
        done
        sync
        umount /mnt/cache
        echo "RESULT lr_corrupt_core=OK"
        ;;

    plant-recovery-request)
        store_idx=$(find_mtd store cache)
        mount -t jffs2 -o rw "/dev/mtdblock${store_idx}" /mnt/cache
        mkdir -p /mnt/cache/kernel6/boot
        printf 'data-unmountable\n' > /mnt/cache/kernel6/boot/recovery-request.new
        sync
        mv /mnt/cache/kernel6/boot/recovery-request.new /mnt/cache/kernel6/boot/recovery-request
        sync
        umount /mnt/cache
        echo "RESULT lr_plant_recovery_request=OK"
        ;;

    plant-leftover-new)
        store_idx=$(find_mtd store cache)
        # Fresh JFFS2 in the Layout R store window over stock-derived
        # bytes: erase the window (74 eraseblocks), then leave only the
        # torn-write half of a recovery request behind.
        dd if=/dev/zero bs=65536 count=74 2>/dev/null | tr '\000' '\377' > "/dev/mtdblock${store_idx}"
        mount -t jffs2 -o rw "/dev/mtdblock${store_idx}" /mnt/cache
        mkdir -p /mnt/cache/kernel6/boot
        printf 'data-unmountable\n' > /mnt/cache/kernel6/boot/recovery-request.new
        sync
        umount /mnt/cache
        echo "RESULT lr_plant_leftover_new=OK"
        ;;

    recovery-key)
        data_idx=$(find_mtd data)
        store_idx=$(find_mtd store cache)
        mount -t jffs2 -o ro "/dev/mtdblock${data_idx}" /mnt/data
        for k in /mnt/data/upper/home/root/.ssh/authorized_keys /mnt/data/home/root/.ssh/authorized_keys; do
            if [ -s "$k" ]; then
                cp "$k" /tmp/migration.pub
                break
            fi
        done
        [ -s /tmp/migration.pub ]
        umount /mnt/data
        /fixture/k6-stage /fixture/stage-recovery-key.sh /tmp/migration.pub
        mount -t jffs2 -o ro "/dev/mtdblock${store_idx}" /mnt/cache
        test -s /mnt/cache/kernel6/recovery/authorized_keys
        [ "$(sha256sum /mnt/cache/kernel6/recovery/authorized_keys | awk '{ print $1 }')" = "$(sha256sum /tmp/migration.pub | awk '{ print $1 }')" ]
        umount /mnt/cache
        # Erase mtd4 (all 0xFF) through the block device: the production
        # mtdflash refuses Malta phram, and recovery must find no mtd4 keys.
        dd if=/dev/zero bs=65536 count=89 2>/dev/null | tr '\000' '\377' > "/dev/mtdblock${data_idx}"
        echo "RESULT lr_recovery_key=OK"
        ;;

    extract-hub1-data)
        data_idx=$(find_mtd data)
        mount -t jffs2 -o ro "/dev/mtdblock${data_idx}" /mnt/data
        df -k /mnt/data
        # sd_mod is a module in the Malta test kernel. Without it /dev/sda is
        # absent and tar -cf /dev/sda would silently create a regular file on
        # devtmpfs: the archive would die with the VM and the host would read
        # an all-zero image back (an empty tar). Load it, then refuse loudly
        # if the disk is still not a block device.
        insmod /fixture/sd_mod.ko 2>/dev/null
        [ -b /dev/sda ] || { echo "extract-hub1-data: no /dev/sda block device (sd_mod?)" >&2; exit 1; }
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
        # This PR's payload replaces the hub's copies (the update's mtd4
        # footprint): init.sh's exact retirement list, the payload binaries
        # and scripts, and the same /etc, /usr, /opt and /pkg files the
        # installer writes into the overlay upper.
        rm -f /mnt/data/data/codex/bin/busybox-extra \
              /mnt/data/data/codex/bin/k6-insmod /mnt/data/data/codex/bin/k6-loop
        for b in codex_ble codex_bt_pair_agent codex_bthid_keyboard codex_dhcpd \
                 codex_hal_ltcp codex_hbus codex_hubd codex_portal codex_usbeth \
                 codex_webui dropbearmulti plugin-service melodious-usbd; do
            cp "/fixture/payload-bin/$b" "/mnt/data/data/codex/bin/$b"
            chmod 755 "/mnt/data/data/codex/bin/$b"
        done
        for s in init.sh ble_service.sh bundled_plugins.sh codex_breadcrumb.sh \
                 hubd_service.sh matter_usb.sh offline_egress_guard.sh recovery_ap.sh \
                 usb_eth_service.sh usb_port_service.sh; do
            cp "/fixture/payload/$s" "/mnt/data/data/codex/$s"
            chmod 755 "/mnt/data/data/codex/$s"
        done
        cp /fixture/payload/dropbear /fixture/payload/dropbearkey /mnt/data/usr/sbin/
        chmod 755 /mnt/data/usr/sbin/dropbear /mnt/data/usr/sbin/dropbearkey
        cp /fixture/payload/rcS.local /mnt/data/etc/init.d/rcS.local
        chmod 755 /mnt/data/etc/init.d/rcS.local
        mkdir -p /mnt/data/opt/luaworks/tasks/connectserver
        cp /fixture/payload/netservicestarter.lua /mnt/data/opt/luaworks/tasks/connectserver/
        mkdir -p /mnt/data/pkg/codexactivity /mnt/data/pkg/codexmqtt
        cp /fixture/payload/codexactivity.lua /mnt/data/pkg/codexactivity/
        cp /fixture/payload/codexmqtt.lua /mnt/data/pkg/codexmqtt/
        sync
        report_data p0
        # The update installs the first-party plugins (bundled_plugins.sh
        # ensure) and retires the daemons they replace (bundled_plugins.sh
        # retire). The packages are copied into the plugin's first
        # generation slot; on JFFS2 an installed generation costs about the
        # package's own (compressed) size.
        install_plugins p1 /fixture/plugins1
        rm -f /mnt/data/data/codex/bin/codex_webos /mnt/data/data/codex/webos_service.sh \
              /mnt/data/data/codex/bin/codex_androidtv /mnt/data/data/codex/androidtv_service.sh
        sync
        report_data p1
        # Extra (TV) plugin waves, largest pair first: the worst realistic
        # cases for the mtd4 floor.
        install_plugins p2 /fixture/plugins2
        sync
        report_data p2
        install_plugins p3 /fixture/plugins3
        sync
        report_data p3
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
