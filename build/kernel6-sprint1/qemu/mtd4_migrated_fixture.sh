#!/bin/sh
# Disposable QEMU initramfs helper for qemu_test.sh mtd4-migrated.
# Runs as PID 1 in QEMU Malta with Layout R phram 16 MiB flash.
set -eu
export PATH=/bin BUSYBOX=/bin/busybox
mount -t proc proc /proc
mount -t sysfs sysfs /sys
mount -t devtmpfs dev /dev

label=$(cat /fixture/label)
floor_kib=$(cat /fixture/floor-kib)
write_raw=$(cat /fixture/write-raw)
check_synthetic=$(cat /fixture/check-synthetic)

find_mtd() {
    while IFS= read -r _l; do
        case "$_l" in mtd[0-9]*:*) ;; *) continue ;; esac
        _d=${_l%%:*}
        _n=${_l#*\"}
        _n=${_n%\"*}
        if [ "$_n" = "$1" ]; then
            echo "${_d#mtd}"
            return 0
        fi
    done < /proc/mtd
    return 1
}

check_dmesg_clean() {
    bad=$(dmesg | grep -iE 'jffs2:.*(err|warn|crc|argh|oops|magic|corrupt|fail|bad|invalid)' || true)
    if [ -n "$bad" ]; then
        echo "jffs2 dmesg errors detected:" >&2
        echo "$bad" >&2
        return 1
    fi
    return 0
}

data_idx=$(find_mtd data)
dev="/dev/mtdblock${data_idx}"

if [ "$write_raw" = "1" ]; then
    # Mimic mtdflash write data: erase all 89 x 64 KiB EBs to 0xFF, then write
    # the truncated 64 KiB-aligned image so trailing EBs remain erased 0xFF.
    dd if=/dev/zero bs=65536 count=89 2>/dev/null | tr '\000' '\377' > "$dev"
    dd if=/fixture/mtd4.jffs2 of="$dev" bs=65536 2>/dev/null
    sync
fi

mount -t jffs2 -o rw "$dev" /mnt/data
check_dmesg_clean

total_kib=$(df -k /mnt/data | awk 'NR == 2 { print $2 }')
used_kib=$(df -k /mnt/data | awk 'NR == 2 { print $3 }')
avail_kib=$(df -k /mnt/data | awk 'NR == 2 { print $4 }')
echo "=== mtd4-migrated ${label} df -k ==="
df -k /mnt/data
echo "RESULT mtd4_mig_${label}_total_kib=${total_kib}"
echo "RESULT mtd4_mig_${label}_used_kib=${used_kib}"
echo "RESULT mtd4_mig_${label}_avail_kib=${avail_kib}"

# Strictly /upper and empty /work at raw partition root.
entries=$(ls -A /mnt/data | sort | tr '\n' ' ')
[ "$entries" = "upper work " ] || { echo "unexpected root entries: '$entries'" >&2; exit 1; }
[ -z "$(ls -A /mnt/data/work)" ] || { echo "/work is not empty" >&2; exit 1; }
[ "$(stat -c '%a' /mnt/data/upper)" = "755" ] || { echo "upper mode mismatch" >&2; exit 1; }
[ "$(stat -c '%a' /mnt/data/work)" = "700" ] || { echo "work mode mismatch" >&2; exit 1; }
echo "RESULT mtd4_mig_${label}_layout=OK"

# Verify every expected regular file SHA-256, mode, uid:gid, symlink, FIFO/socket/chrdev, hardlink.
if [ -s /fixture/verify-files.txt ]; then
    while IFS='|' read -r kind rel want_a want_b want_c; do
        [ -n "$kind" ] || continue
        p="/mnt/data/$rel"
        case "$kind" in
            reg)
                test -f "$p" && test ! -L "$p"
                got_sha=$(sha256sum "$p" | awk '{ print $1 }')
                got_meta=$(stat -c '%a:%u:%g' "$p")
                [ "$got_sha" = "$want_a" ] || { echo "sha mismatch: $rel" >&2; exit 1; }
                [ "$got_meta" = "$want_b" ] || { echo "meta mismatch: $rel ($got_meta != $want_b)" >&2; exit 1; }
                ;;
            dir)
                test -d "$p" && test ! -L "$p"
                got_meta=$(stat -c '%a:%u:%g' "$p")
                [ "$got_meta" = "$want_a" ] || { echo "dir meta mismatch: $rel ($got_meta != $want_a)" >&2; exit 1; }
                ;;
            lnk)
                test -L "$p"
                got_t=$(readlink "$p")
                [ "$got_t" = "$want_a" ] || { echo "symlink mismatch: $rel ($got_t != $want_a)" >&2; exit 1; }
                ;;
            fifo)
                test -p "$p"
                [ "$(stat -c '%a' "$p")" = "$want_a" ]
                ;;
            sock)
                test -S "$p"
                [ "$(stat -c '%a' "$p")" = "$want_a" ]
                ;;
            chr)
                test -c "$p"
                [ "$(stat -c '%a:%t:%T' "$p")" = "$want_a" ] || { echo "chr mismatch: $rel" >&2; exit 1; }
                ;;
            hlink)
                i1=$(stat -c '%i' "/mnt/data/$rel")
                i2=$(stat -c '%i' "/mnt/data/$want_a")
                [ "$i1" = "$i2" ] || { echo "hardlink mismatch: $rel vs $want_a ($i1 != $i2)" >&2; exit 1; }
                ;;
            opaque)
                /fixture/xattr-check assert-val "$p" trusted.overlay.opaque y
                ;;
            absent)
                test ! -e "$p" && test ! -L "$p"
                ;;
            *)
                echo "unknown verify kind: $kind" >&2
                exit 1
                ;;
        esac
    done < /fixture/verify-files.txt
    echo "RESULT mtd4_mig_${label}_verify=OK"
fi

if [ "$check_synthetic" = "1" ]; then
    # Verify legacy trusted.overlay.origin did not survive with original value.
    if /fixture/xattr-check assert-val /mnt/data/upper/etc/opt-opaque trusted.overlay.origin stale 2>/dev/null; then
        echo "stale overlay.origin survived on upper/etc/opt-opaque" >&2
        exit 1
    fi
fi

# Exercise write / modify / delete / sync / unmount / remount (GC + free-space accounting).
mkdir -p /mnt/data/upper/data/codex/.mig-rw-test
printf 'first-pass\n' > /mnt/data/upper/data/codex/.mig-rw-test/a.txt
printf 'overwrite-me\n' > /mnt/data/upper/data/codex/.mig-rw-test/b.txt
ln -s a.txt /mnt/data/upper/data/codex/.mig-rw-test/link.txt
sync
umount /mnt/data

mount -t jffs2 -o rw "$dev" /mnt/data
check_dmesg_clean
[ "$(cat /mnt/data/upper/data/codex/.mig-rw-test/a.txt)" = "first-pass" ]
[ "$(readlink /mnt/data/upper/data/codex/.mig-rw-test/link.txt)" = "a.txt" ]
printf 'second-pass-longer-%064d\n' 0 > /mnt/data/upper/data/codex/.mig-rw-test/b.txt
rm -f /mnt/data/upper/data/codex/.mig-rw-test/a.txt
sync
umount /mnt/data

mount -t jffs2 -o rw "$dev" /mnt/data
check_dmesg_clean
test ! -e /mnt/data/upper/data/codex/.mig-rw-test/a.txt
grep -q '^second-pass-longer-' /mnt/data/upper/data/codex/.mig-rw-test/b.txt
rm -rf /mnt/data/upper/data/codex/.mig-rw-test
sync
umount /mnt/data

mount -t jffs2 -o ro "$dev" /mnt/data
check_dmesg_clean
test ! -e /mnt/data/upper/data/codex/.mig-rw-test
post_avail_kib=$(df -k /mnt/data | awk 'NR == 2 { print $4 }')
echo "RESULT mtd4_mig_${label}_post_avail_kib=${post_avail_kib}"
umount /mnt/data

echo "RESULT mtd4_mig_${label}_rw_remount=OK"
if [ "$avail_kib" -ge "$floor_kib" ]; then
    echo "RESULT mtd4_mig_${label}_floor=OK"
else
    echo "RESULT mtd4_mig_${label}_floor=BELOW_${avail_kib}"
fi
echo "RESULT mtd4_migrated_fixture=OK"
while :; do sleep 60; done
