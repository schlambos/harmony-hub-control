#!/bin/bash
# Off-hub Gate 2 tests in QEMU malta (big endian, 24Kc) with out/vmlinux-malta (build.sh malta:
# the Hub kernel's source, patches and file system options) and the Hub 2 flash backup.
#
# The 16 MB flash dump is loaded into guest RAM at 128 MB (-device loader, outside the RAM the
# kernel uses); phram makes it an MTD device and the stock mtdparts split it: /proc/mtd,
# mtd0-mtd6 and /dev/mtdblock3 are the Hub's, and mtdblock3 reads memory as the Hub's reads the
# SPI NOR.
#
#   qemu_test.sh fs       mount the stock root (squashfs LZMA) and data/cache (JFFS2) READ ONLY,
#                         read every file, export a tar (out/qemu/stock-fs.tar); MD5 of every
#                         partition before and after must equal the backup's
#   qemu_test.sh boot     boot the same built-in /init and stock /sbin/init; verify
#                         the overlay, SSH and virtual Wi-Fi through the serial shell
#   qemu_test.sh rw       two boots: the data partition is the writable layer, a write persists,
#                         only mtd4 changes (boot is the read-only-era test: it expects no change)
#   qemu_test.sh all      fs and rw
#
# BACKUP (read-only mount in docker.sh) holds mtd0.bin..mtd6.bin and SHA256SUMS.txt.
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
OUT_DIR="${OUT_DIR:-$HERE/../out}"
BACKUP="${BACKUP:-/backup}"
WORK="${WORK:-/tmp}"
T="$WORK/qemu"
R="$OUT_DIR/qemu"
KERNEL="$OUT_DIR/vmlinux-malta"
BUSYBOX="$OUT_DIR/busybox-mips-static"
FLASH_ADDR=0x8000000
# QEMU malta passes at most 255 characters of command line: a short MTD name (the partition
# names, offsets and sizes are the stock mtdparts)
MTD="phram.phram=nor,$FLASH_ADDR,16Mi,64ki mtdparts=nor:64k(u-boot)ro,960k(kernel),960k(kernel2),4096k(root)ro,5120k(data)ro,5120k(cache)ro,64k(mfg)ro"
# RAM for the kernel: 0-128 MB, and 144-256 MB when QEMU puts an initrd near 256 MB; the flash
# dump sits at 128-144 MB
KARGS="mem=128M@0 mem=112M@144M console=ttyS0 $MTD"
KARGS_NOINITRD="mem=64M console=ttyS1 $MTD"
QEMU=(qemu-system-mips -M malta -cpu 24Kc -m 256 -display none -monitor none
      -no-reboot -nic none -vga none -kernel "$KERNEL")
mkdir -p "$T" "$R"

flash_image() {  # $1 output: mtd0..mtd6 of the backup, checked against SHA256SUMS.txt
    (cd "$BACKUP" && sha256sum -c --quiet SHA256SUMS.txt) || { echo "Error: backup SHA256 mismatch" >&2; exit 1; }
    cat "$BACKUP"/mtd{0,1,2,3,4,5,6}.bin > "$1"
    [ "$(stat -c %s "$1")" = 16777216 ] || { echo "Error: flash image is not 16 MB" >&2; exit 1; }
}

part_sums() {  # $1 flash image: MD5 of each stock partition
    python3 - "$1" <<'EOF'
import hashlib, sys
d = open(sys.argv[1], 'rb').read()
parts = [('u-boot', 0x0, 0x10000), ('kernel', 0x10000, 0xf0000), ('kernel2', 0x100000, 0xf0000),
         ('root', 0x1f0000, 0x400000), ('data', 0x5f0000, 0x500000), ('cache', 0xaf0000, 0x500000),
         ('mfg', 0xff0000, 0x10000)]
for i, (n, o, s) in enumerate(parts):
    b = d[o:o + s]
    print(f"mtd{i} {n:8s} {hashlib.md5(b).hexdigest()} erased(0xFF)={b.count(0xff) * 100 // s}%")
EOF
}

initramfs() {  # $1 staging dir, $2 init script, $3 output cpio, applets...
    local st="$1" init="$2" out="$3"; shift 3
    rm -rf "$st" && mkdir -p "$st"/{bin,dev,proc,sys,tmp,mnt/root,mnt/data,mnt/cache}
    cp "$BUSYBOX" "$st/bin/busybox"
    for a in "$@"; do ln -sf busybox "$st/bin/$a"; done
    cp "$init" "$st/init" && chmod 755 "$st/init"
    (cd "$st" && find . | cpio -o -H newc --quiet) > "$out"
}

test_fs() {
    initramfs "$T/initramfs" "$HERE/fs_test_init.sh" "$T/fs-initrd.cpio" \
        sh mount umount ls cat find grep wc md5sum dmesg tar uname sync poweroff
    flash_image "$T/flash-fs.bin"
    part_sums "$T/flash-fs.bin" > "$R/fs-parts-backup.txt"
    rm -f "$T/out.img" && truncate -s 64M "$T/out.img"
    timeout 1200 "${QEMU[@]}" -serial stdio -initrd "$T/fs-initrd.cpio" \
        -device loader,file="$T/flash-fs.bin",addr=$FLASH_ADDR,force-raw=on \
        -drive file="$T/out.img",format=raw,if=ide,index=0 \
        -append "$KARGS rdinit=/init" < /dev/null | tee "$R/fs-test.log"
    # MD5 of each partition read in the guest before the mounts and after the unmounts, against
    # the backup's
    python3 - "$R/fs-test.log" "$R/fs-parts-backup.txt" <<'EOF' | tee -a "$R/fs-test.log"
import re, sys
log = open(sys.argv[1], errors='replace').read()
backup = {f"mtd{l.split()[0][3:]}": l.split()[2] for l in open(sys.argv[2])}
ok = True
for phase in ('before', 'after'):
    got = dict((m.group(2), m.group(1)) for m in re.finditer(rf'^MD5{phase} ([0-9a-f]{{32}})  /dev/(mtd\d)$', log, re.M))
    for mtd, want in sorted(backup.items()):
        same = got.get(mtd) == want
        ok &= same
        print(f"{phase:6s} {mtd} {got.get(mtd)} {'== backup' if same else '!= backup ' + want}")
print(f"RESULT partitions_unchanged={'YES' if ok else 'NO'}")
sys.exit(not ok)
EOF
    python3 - "$T/out.img" "$R/stock-fs.tar" <<'EOF'
import sys, tarfile
with tarfile.open(sys.argv[1]) as src, tarfile.open(sys.argv[2], 'w') as dst:
    for m in src:
        dst.addfile(m, src.extractfile(m) if m.isfile() else None)
EOF
    grep '^RESULT' "$R/fs-test.log"
}

test_boot() {
    local secs="${BOOT_SECONDS:-100}"
    flash_image "$T/flash-boot.bin"
    part_sums "$T/flash-boot.bin" > "$R/boot-parts-before.txt"
    rm -f "$T/flash-boot.after"
    local files='test -x /data/rootssh/bin/dropbear && test -x /usr/sbin/dropbear && test -x /etc/init.d/rcS.local && test -s /home/root/.ssh/authorized_keys && grep -q "^[[:space:]]*psk=" /etc/wpa_supplicant.conf && echo RESULT overlay_files=OK'
    local daemons='test -n "$(pidof dropbear)" && grep -q ":0016 .* 0A " /proc/net/tcp && echo RESULT dropbear_listens=OK; /usr/sbin/wpa_supplicant -v; /usr/sbin/wpa_cli -i ath0 status | grep "^wpa_state="'
    python3 "$HERE/qemu_run.py" --log "$R/boot-test.log" --seconds "$secs" \
        --expect "handing over to stock /sbin/init" \
        --send '+20:\r' --send '+22:echo RESULT serial_shell=OK; uname -a; cat /proc/mtd; mount\r' \
        --send "+25:$files\r" --send "+45:$daemons\r" --send '+48:ps\r' \
        --pmemsave "$FLASH_ADDR:0x1000000:$T/flash-boot.after" -- \
        "${QEMU[@]}" -serial null -serial stdio \
        -device loader,file="$T/flash-boot.bin",addr=$FLASH_ADDR,force-raw=on \
        -append "$KARGS_NOINITRD rdinit=/init"
    part_sums "$T/flash-boot.after" > "$R/boot-parts-after.txt"
    if cmp -s "$T/flash-boot.bin" "$T/flash-boot.after"; then
        echo "RESULT boot_partitions_unchanged=YES" | tee -a "$R/boot-test.log"
    else
        echo "RESULT boot_partitions_unchanged=NO" | tee -a "$R/boot-test.log"
        return 1
    fi
    grep -aE '^(RESULT |wpa_state=)|sprint1c-init:|SIGSEGV to hal' "$R/boot-test.log"
    for result in serial_shell overlay_files dropbear_listens; do
        grep -aq "^RESULT $result=OK" "$R/boot-test.log" || return 1
    done
    grep -aq '^wpa_state=' "$R/boot-test.log"
}

# The data partition is the writable layer (init.c: overlay upper and work on mtd4). Boot 1 starts
# from the backup: /init moves mtd4's top level into upper/, the stock files must still be seen,
# and a file written in the root must reach the flash. Boot 2 starts from boot 1's flash: the
# file must still be there and nothing may be moved twice. Only mtd4 may change. The typed
# checks print O""K so that a wrapped echo of the command can never pass for the result. (The stock
# BusyBox has no sync applet; JFFS2 on NOR writes through.)
test_rw() {
    local secs="${BOOT_SECONDS:-100}" mtd_rw="${MTD/5120k(data)ro/5120k(data)}"
    local kargs="mem=64M console=ttyS1 $mtd_rw rdinit=/init"
    local files='test -x /data/rootssh/bin/dropbear && test -x /usr/sbin/dropbear && test -x /etc/init.d/rcS.local && test -s /home/root/.ssh/authorized_keys && grep -q "^[[:space:]]*psk=" /etc/wpa_supplicant.conf && echo RESULT overlay_files=O""K'
    local layer='grep -q "^overlay / overlay .*upperdir=/data/upper,workdir=/data/work" /proc/mounts && echo RESULT data_is_upper=O""K'
    flash_image "$T/flash-rw1.bin"
    rm -f "$T/flash-rw1.after" "$T/flash-rw2.after"
    python3 "$HERE/qemu_run.py" --log "$R/rw-boot1.log" --seconds "$secs" \
        --expect "handing over to stock /sbin/init" \
        --send '+20:\r' --send "+22:$files\r" --send "+25:$layer\r" \
        --send '+28:echo k6-rw-test > /etc/k6-rw-test && mkdir -p /data/k6-rw-dir && echo ok > /data/k6-rw-dir/f && echo RESULT wrote=O""K\r' \
        --pmemsave "$FLASH_ADDR:0x1000000:$T/flash-rw1.after" -- \
        "${QEMU[@]}" -serial null -serial stdio \
        -device loader,file="$T/flash-rw1.bin",addr=$FLASH_ADDR,force-raw=on -append "$kargs"
    python3 "$HERE/qemu_run.py" --log "$R/rw-boot2.log" --seconds "$secs" \
        --expect "handing over to stock /sbin/init" \
        --send '+20:\r' --send "+22:$files\r" --send "+25:$layer\r" \
        --send '+28:test "$(cat /etc/k6-rw-test)" = k6-rw-test && test "$(cat /data/k6-rw-dir/f)" = ok && echo RESULT persisted=O""K\r' \
        --pmemsave "$FLASH_ADDR:0x1000000:$T/flash-rw2.after" -- \
        "${QEMU[@]}" -serial null -serial stdio \
        -device loader,file="$T/flash-rw1.after",addr=$FLASH_ADDR,force-raw=on -append "$kargs"
    python3 - "$T/flash-rw1.bin" "$T/flash-rw1.after" <<'EOF' | tee -a "$R/rw-boot2.log"
import sys
a, b = open(sys.argv[1], 'rb').read(), open(sys.argv[2], 'rb').read()
parts = [(0x0, 0x10000), (0x10000, 0xf0000), (0x100000, 0xf0000), (0x1f0000, 0x400000),
         (0x5f0000, 0x500000), (0xaf0000, 0x500000), (0xff0000, 0x10000)]
changed = [i for i, (o, s) in enumerate(parts) if a[o:o + s] != b[o:o + s]]
print(f"RESULT changed_partitions={','.join(f'mtd{i}' for i in changed) or 'none'}")
print(f"RESULT only_data_changed={'OK' if changed == [4] else 'NO'}")
EOF
    grep -aE '^RESULT |sprint1c-init: (data|mounted|moved|no load)' "$R/rw-boot1.log" "$R/rw-boot2.log"
    for result in overlay_files data_is_upper wrote; do
        grep -aq "^RESULT $result=OK" "$R/rw-boot1.log" || return 1
    done
    for result in overlay_files data_is_upper persisted only_data_changed; do
        grep -aq "^RESULT $result=OK" "$R/rw-boot2.log" || return 1
    done
    grep -aq 'moved [0-9]* top-level' "$R/rw-boot2.log" && return 1
    return 0
}

test_hal() {  # stock hal with/without the libcrashlog preload, top-down vs legacy mmap layout
    initramfs "$T/initramfs-hal" "$HERE/hal_test_init.sh" "$T/hal-initrd.cpio" \
        sh mount umount ls cat grep wc head tail dmesg uname sleep kill chroot mkdir pidof poweroff
    flash_image "$T/flash-hal.bin"
    timeout 600 "${QEMU[@]}" -serial stdio -initrd "$T/hal-initrd.cpio" \
        -device loader,file="$T/flash-hal.bin",addr=$FLASH_ADDR,force-raw=on \
        -append "$KARGS rdinit=/init" < /dev/null | tee "$R/hal-test.log"
    grep -a '^RESULT' "$R/hal-test.log"
}

case "${1:-all}" in
    hal) test_hal ;;
    fs) test_fs ;;
    boot) test_boot ;;
    rw) test_rw ;;
    all) test_fs; test_rw ;;
    *) echo "usage: $0 fs|boot|rw|all" >&2; exit 1 ;;
esac
