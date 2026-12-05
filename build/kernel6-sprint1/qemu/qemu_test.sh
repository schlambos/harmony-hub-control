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
#   qemu_test.sh boot     boot as the Hub image does: root=/dev/mtdblock3 rootfstype=squashfs
#                         init=/sbin/init, no initramfs, getty from the kernel (here on ttyS0);
#                         read-only commands in that shell; partitions compared after the run
#   qemu_test.sh oneshot  the Hub uImage in mtd1: after boot only its 4 magic bytes are zero
#   qemu_test.sh all      the three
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
MTD="phram.phram=nor,$FLASH_ADDR,16Mi,64ki mtdparts=nor:64k(u-boot),960k(kernel),960k(kernel2),4096k(root),5120k(data),5120k(cache),64k(mfg)"
# RAM for the kernel: 0-128 MB, and 144-256 MB when QEMU puts an initrd near 256 MB; the flash
# dump sits at 128-144 MB
KARGS="mem=128M@0 mem=112M@144M console=ttyS0 $MTD"
KARGS_NOINITRD="mem=128M console=ttyS0 $MTD"
QEMU=(qemu-system-mips -M malta -cpu 24Kc -m 256 -nographic -no-reboot -nic none -vga none -kernel "$KERNEL")
mkdir -p "$T" "$R"

flash_image() {  # $1 output: mtd0..mtd6 of the backup, checked against SHA256SUMS.txt
    (cd "$BACKUP" && sha256sum -c --quiet SHA256SUMS.txt) || { echo "Error: backup SHA256 mismatch" >&2; exit 1; }
    cat "$BACKUP"/mtd{0,1,2,3,4,5,6}.bin > "$1"
    [ "$(stat -c %s "$1")" = 16777216 ] || { echo "Error: flash image is not 16 MB" >&2; exit 1; }
}

part_sums() {  # $1 flash image: sha256 of each stock partition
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
    timeout 1200 "${QEMU[@]}" -initrd "$T/fs-initrd.cpio" \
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
    local secs="${BOOT_SECONDS:-420}"
    flash_image "$T/flash-boot.bin"
    part_sums "$T/flash-boot.bin" > "$R/boot-parts-before.txt"
    rm -f "$T/flash-boot.after"
    # the kernel's getty (patches/0007) on ttyS0 here; commands only read state
    python3 "$HERE/qemu_run.py" --log "$R/boot-test.log" --seconds "$secs" \
        --expect "Run /sbin/init as init process" \
        --send "+150:\r" --send "+155:echo SHELL-ON-CONSOLE; uname -a; cat /proc/cmdline\r" \
        --send "+165:cat /proc/mtd; mount; ps\r" --send "+180:dmesg | tail -40\r" \
        --pmemsave "$FLASH_ADDR:0x1000000:$T/flash-boot.after" -- \
        "${QEMU[@]}" -device loader,file="$T/flash-boot.bin",addr=$FLASH_ADDR,force-raw=on \
        -append "harmony_getty.tty=ttyS0 $KARGS_NOINITRD root=/dev/mtdblock3 rootfstype=squashfs init=/sbin/init"
    part_sums "$T/flash-boot.after" > "$R/boot-parts-after.txt"
    echo "=== partitions before / after the QEMU boot"
    paste -d'\n' "$R/boot-parts-before.txt" "$R/boot-parts-after.txt"
    if cmp -s "$R/boot-parts-before.txt" "$R/boot-parts-after.txt"; then
        echo "RESULT boot_partitions_unchanged=YES" | tee -a "$R/boot-test.log"
    else
        echo "RESULT boot_partitions_unchanged=NO" | tee -a "$R/boot-test.log"
    fi
    grep -E "Run /sbin/init|VFS: Mounted root|harmony-getty|SHELL-ON-CONSOLE|Kernel panic" "$R/boot-test.log" | head -20
}

test_oneshot() {
    # the Hub image in mtd1 of a flash copy; after a boot only its 4 magic bytes may differ (zero).
    # The one-shot reads only the 64-byte header: an image larger than mtd1 is cut to 0xF0000 here
    local img="${ONESHOT_IMAGE:-$OUT_DIR/harmony-hub-k6s1b.uImage}"
    flash_image "$T/flash-oneshot.bin"
    python3 - "$T/flash-oneshot.bin" "$img" <<'EOF'
import sys
f, img = sys.argv[1], open(sys.argv[2], 'rb').read()[:0xf0000]
d = bytearray(open(f, 'rb').read())
d[0x10000:0x100000] = img + b'\xff' * (0xf0000 - len(img))
open(f, 'wb').write(d)
EOF
    printf '#!/bin/sh\nexport PATH=/bin\nmount -t proc proc /proc\ncat /proc/mtd\ndmesg | grep -i oneshot\nsleep 2\n' > "$T/oneshot-init"
    initramfs "$T/initramfs-oneshot" "$T/oneshot-init" "$T/oneshot-initrd.cpio" sh mount cat grep dmesg sleep
    rm -f "$T/flash-oneshot.after"
    python3 "$HERE/qemu_run.py" --log "$R/oneshot-test.log" --seconds 200 \
        --pmemsave "$FLASH_ADDR:0x1000000:$T/flash-oneshot.after" -- \
        "${QEMU[@]}" -initrd "$T/oneshot-initrd.cpio" \
        -device loader,file="$T/flash-oneshot.bin",addr=$FLASH_ADDR,force-raw=on \
        -append "$KARGS rdinit=/init"
    grep -i "oneshot" "$R/oneshot-test.log" || true
    python3 - "$T/flash-oneshot.bin" "$T/flash-oneshot.after" <<'EOF' | tee -a "$R/oneshot-test.log"
import sys
a, b = open(sys.argv[1], 'rb').read(), open(sys.argv[2], 'rb').read()
diff = [i for i in range(len(a)) if a[i] != b[i]] if len(a) == len(b) else ['size']
print(f"RESULT changed_bytes={len(diff)} at={[hex(i) for i in diff[:8]]}")
print(f"RESULT magic_before={a[0x10000:0x10004].hex()} magic_after={b[0x10000:0x10004].hex()}")
ok = diff == [0x10000, 0x10001, 0x10002, 0x10003] and b[0x10000:0x10004] == b'\0\0\0\0'
print(f"RESULT oneshot={'OK' if ok else 'FAIL'}")
EOF
}

case "${1:-all}" in
    fs) test_fs ;;
    boot) test_boot ;;
    oneshot) test_oneshot ;;
    all) test_fs; test_boot; test_oneshot ;;
    *) echo "usage: $0 fs|boot|oneshot|all" >&2; exit 1 ;;
esac
