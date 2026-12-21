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
#   qemu_test.sh boot     alias for rw
#   qemu_test.sh rw       two boots: the data partition is the writable layer, a write persists,
#                         and only mtd4 changes
#   qemu_test.sh recovery reject a real read-only mtd4, test recovery Wi-Fi/SSH, and flatten
#                         copies of mtd4 in planned and serial recovery boots
#   qemu_test.sh migration exercise flat, migrated, mixed, low-space and power-cut data layouts
#   qemu_test.sh recovery-ap start the Melodious recovery AP on the nl80211 radio
#   qemu_test.sh store    clean and second-set boots, corrupted and mislabeled stores
#   qemu_test.sh capacity stage both Hub sets on a copy of live mtd5 and reclaim space on mtd4
#   qemu_test.sh wifi3    WPA3/PMF hwsim: WPA2, transition, WPA3-only, hunting-only APs
#   qemu_test.sh ble      W7 two-controller proof: hci_vhci makes hci0+hci1; codex_ble
#                         claims hci1 via HCI_CHANNEL_USER (hci0 stays up, kernel-owned),
#                         and a userspace vhci peer runs scan/pair/GATT/HOGP round-trips
#   qemu_test.sh wifi5g   two-radio 5 GHz USB Wi-Fi proof (mac80211_hwsim radios=3: AP,
#                         built-in, dongle): dongle-absent timeout, promotion to ath0,
#                         unplug fallback guard, recovery AP on ath9 (wifi5g_check.sh)
#   qemu_test.sh mtd-rw   tools/mtd-rw on read-only partitions: refusal, mtd5 only, stage, re-verify
#   qemu_test.sh night    night mode for the front light (#279): the Hub's harmony_pimento.c on
#                         malta against a stand-in GPIO chip; the filter truth table, the
#                         "Find my hub" bypass, restore on off, and the saved setting across
#                         reboots (applied by the real /init from /data/codex/night_mode.conf)
#   qemu_test.sh oneslot  one-slot mtd1 kexec trampoline -> SHA-256 stage-2 -> stock init (rw +
#                         night mode + mtd2 stock untouched), missing/corrupt stage-2 no-panic
#                         fault halt, previous fallback, and mtdflash header-last write
#   qemu_test.sh stage-recovery  k6-stage-recovery puts the recovery image on the stock mtd5
#                         with no shell or BusyBox in reach, before and while /cache is mounted;
#                         refused and failed bundles keep the active pointer, an interrupted
#                         copy is redone, and only mtd5 changes
#   qemu_test.sh factoryreset  Pair-held factory reset erases mtd4 only: the store on mtd5
#                         (stage-2, module sets, boot pointers) survives and the next boot is
#                         an ordinary 6.18 boot on a fresh data partition
#   qemu_test.sh pack     the read-only SquashFS-xz core pack: a good pack is verified by
#                         SHA-256 and mounted by loop; corrupt, missing and wrong-ID packs are
#                         never mounted and never stop boot (the wrong-ID case is also what an
#                         interrupted store update leaves behind)
#   qemu_test.sh matter   Matter step 1 plumbing on the Malta test kernel (64 MiB):
#                         IPv6 link-local + ULA only with the IPv4 guard unchanged, zram
#                         swap under the memory-spike replay, USB swap behind it,
#                         and the verified USB pack (good, corrupt, missing, late,
#                         safe eject). Needs the qemu-test-modules fixture and a
#                         run via docker.sh (mksquashfs/mkfs.ext4/mkswap/sfdisk
#                         and the MIPS cross compiler for memhog)
#   qemu_test.sh ula      Matter step 1b ULA proof (D13, PR #533): two Malta
#                         guests on one socket LAN; the peer advertises a ULA
#                         and a global prefix by RA plus a Route Information
#                         Option for an off-link ULA prefix, and the hub (real
#                         egress guard on a tick) accepts ULA and reaches both
#                         hosts (on-link and via RIO) but never uses the global
#                         prefix and never installs an IPv6 default route
#                         (sampled continuously), with link-local and IPv4
#                         unchanged
#   qemu_test.sh budget   measured mtd5 (stage-2 + core.sqfs + dongle.sqfs) and Hub 1 mtd4
#                         usage; needs HUB1_BACKUP
#   qemu_test.sh all      fs and rw; the recovery mode also needs the test-only binaries below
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
BUSYBOX="$OUT_DIR/busybox-mips-static"       # recovery-only applets (httpd, udhcpd, ...)
SLIM_BUSYBOX="$OUT_DIR/busybox"              # the complete 1.37 in the slim root's /bin/busybox
FLASH_ADDR=0x8000000
# QEMU malta passes at most 255 characters of command line: a short MTD name (the partition
# names, offsets and sizes are the stock mtdparts)
MTD="phram.phram=nor,$FLASH_ADDR,16Mi,64ki mtdparts=nor:64k(u-boot)ro,960k(kernel),960k(kernel2),4096k(root)ro,5120k(data)ro,5120k(cache)ro,64k(mfg)ro"
MEMORY="mem=128M@0 mem=112M@144M console=ttyS1"
MTD_DATA_RW="${MTD/5120k(data)ro/5120k(data)}"
MTD_BOTH_RW="${MTD_DATA_RW/5120k(cache)ro/5120k(cache)}"
# RAM for the kernel: 0-128 MB, and 144-256 MB when QEMU puts an initrd near 256 MB; the flash
# dump sits at 128-144 MB
KARGS="mem=128M@0 mem=112M@144M console=ttyS0 $MTD"
QEMU=(qemu-system-mips -M malta -cpu 24Kc -m 256 -display none -monitor none
      -no-reboot -nic none -vga none -kernel "$KERNEL")
mkdir -p "$T" "$R"

guest_result() {
    grep -aE "^RESULT $1=OK[[:space:]]*$" "$2"
}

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

initramfs() {  # $1 staging dir, $2 init script, $3 output cpio
    # The fixture runs on the slim root's own BusyBox, not the recovery BusyBox
    # and not a test-staged busybox-extra: /init installs every applet link the
    # built binary carries, then runs the fixture script under its ash.
    local st="$1" init="$2" out="$3"; shift 3
    [ -s "$SLIM_BUSYBOX" ] || { echo "initramfs: $SLIM_BUSYBOX missing (build the complete BusyBox 1.37)" >&2; return 1; }
    rm -rf "$st" && mkdir -p "$st"/{bin,dev,proc,sys,tmp,mnt/root,mnt/data,mnt/cache}
    cp "$SLIM_BUSYBOX" "$st/bin/busybox"
    ln -sf busybox "$st/bin/sh"
    for a in "$@"; do ln -sf busybox "$st/bin/$a"; done
    cat > "$st/init" <<'EOF'
#!/bin/sh
/bin/busybox --install -s /bin >/dev/null 2>&1
exec /bin/busybox sh /init.real
EOF
    cp "$init" "$st/init.real"
    chmod 755 "$st/init" "$st/init.real"
    (cd "$st" && find . | cpio -o -H newc --quiet) > "$out"
}

initramfs_recovery() {  # $1 staging dir, $2 init script, $3 output cpio, applets...
    # The recovery BusyBox (build.sh busybox) for the gates that need its
    # servers (udhcpd, httpd) or wireless tools (brctl, iwconfig). The 3.0
    # gates that run hub scripts use initramfs() and the slim root's binary.
    local st="$1" init="$2" out="$3"; shift 3
    rm -rf "$st" && mkdir -p "$st"/{bin,dev,proc,sys,tmp,mnt/root,mnt/data,mnt/cache}
    cp "$BUSYBOX" "$st/bin/busybox"
    for a in "$@"; do ln -sf busybox "$st/bin/$a"; done
    cp "$init" "$st/init" && chmod 755 "$st/init"
    (cd "$st" && find . | cpio -o -H newc --quiet) > "$out"
}

cache_fixture() {  # name, input flash, output flash, action, then any module-set tarballs
    local name="$1" in="$2" out="$3" action="$4"
    local fixture="$T/$name" initrd="$T/$name.cpio" archive
    shift 4
    initramfs "$fixture" "$HERE/cache_fixture.sh" "$initrd" \
        sh mount umount mkdir mv rm ln cp cat grep awk df sync sleep
    mkdir -p "$fixture"/fixture/sets
    cp "$OUT_DIR/k6-stage" "$fixture/fixture/"
    cp "$HERE/../tools/stage-module-set.sh" "$fixture/fixture/"
    printf '%s\n' "$action" > "$fixture/fixture/mode"
    cp "$OUT_DIR/qemu-module-id" "$fixture/fixture/expected-id"
    if [ "$action" = credentials ]; then
        cp "$HERE/recovery_fixture.sh" "$fixture/fixture/"
        cp "$OUT_DIR/qemu-dropbearmulti" "$fixture/fixture/dropbearmulti"
    fi
    for archive in "$@"; do tar -C "$fixture/fixture/sets" -xf "$archive"; done
    (cd "$fixture" && find . | cpio -o -H newc --quiet) > "$initrd"
    rm -f "$out"
    python3 "$HERE/qemu_run.py" --log "$R/$name.log" --seconds "${BOOT_SECONDS:-30}" \
        --expect "RESULT cache_fixture=OK" --pmemsave "$FLASH_ADDR:0x1000000:$out" -- \
        "${QEMU[@]}" -serial null -serial stdio -initrd "$initrd" \
        -device loader,file="$in",addr=$FLASH_ADDR,force-raw=on -append "$MEMORY $MTD_BOTH_RW"
    grep -aE '^(RESULT |mtd[45] |/dev/mtdblock[45] |Module set )' "$R/$name.log"
}

recovery_initrd() {
    local fixture="$1" initrd="$2"
    mkdir -p "$fixture/fixture"
    cp "$HERE/recovery_check.sh" "$fixture/fixture/check.sh"
    cp "$OUT_DIR/qemu-wpa-ap" "$fixture/fixture/wpa-ap"
    cp "$OUT_DIR/qemu-dropbearmulti" "$fixture/fixture/dropbearmulti"
    cp "$OUT_DIR/qemu-xattr-check" "$fixture/fixture/xattr-check"
    cp "$BUSYBOX" "$fixture/fixture/busybox"
    cat > "$fixture/fixture/ap.conf" <<'EOF'
network={
    ssid="Sprint1f-QEMU"
    psk="sprint1f-fixture-only"
    proto=RSN
    pairwise=CCMP
    group=CCMP
    mode=2
    frequency=2412
}
EOF
    cat > "$fixture/fixture/udhcpd.conf" <<'EOF'
start 192.0.2.10
end 192.0.2.10
interface wlan1
option subnet 255.255.255.0
pidfile /var/run/udhcpd.pid
lease_file /tmp/udhcpd.leases
EOF
    (cd "$fixture" && find fixture | cpio -o -H newc --quiet) > "$initrd"
}

test_fs() {
    [ -s "$OUT_DIR/qemu-test-modules/sd_mod.ko" ] || { echo "fs: $OUT_DIR/qemu-test-modules/sd_mod.ko missing (run build.sh malta first)" >&2; return 1; }
    initramfs "$T/initramfs" "$HERE/fs_test_init.sh" "$T/fs-initrd.cpio" \
        sh mount umount ls cat find grep wc md5sum dmesg tar uname sync poweroff insmod sleep
    mkdir -p "$T/initramfs/fixture"
    cp "$OUT_DIR/qemu-test-modules/sd_mod.ko" "$T/initramfs/fixture/sd_mod.ko"
    (cd "$T/initramfs" && find . | cpio -o -H newc --quiet) > "$T/fs-initrd.cpio"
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

# The data partition is the writable layer (init.c: overlay upper and work on mtd4). Boot 1 starts
# from the backup: /init moves mtd4's top level into upper/, the stock files must still be seen,
# and a file written in the root must reach the flash. Boot 2 starts from boot 1's flash: the
# file must still be there and nothing may be moved twice. Only mtd4 may change. The typed
# checks print O""K so that a wrapped echo of the command can never pass for the result. (The stock
# BusyBox has no sync applet; JFFS2 on NOR writes through.)
test_rw() {
    local secs="${BOOT_SECONDS:-100}"
    local kargs="mem=64M console=ttyS1 $MTD_DATA_RW rdinit=/init"
    local files='test -x /data/rootssh/bin/dropbear && test -x /usr/sbin/dropbear && test -x /etc/init.d/rcS.local && test -s /home/root/.ssh/authorized_keys && grep -q "^[[:space:]]*psk=" /etc/wpa_supplicant.conf && echo RESULT overlay_files=O""K'
    local layer='grep -q "^overlay / overlay .*upperdir=/data/upper,workdir=/data/work" /proc/mounts && echo RESULT data_is_upper=O""K'
    flash_image "$T/flash-rw-base.bin"
    cache_fixture rw-cache "$T/flash-rw-base.bin" "$T/flash-rw1.bin" stage "$OUT_DIR/qemu-modules.tar"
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

test_recovery() {
    local fixture="$T/recovery-fixture" base="$T/recovery-base.bin" staged="$T/recovery-staged.bin"
    local data="$T/recovery-data.bin" after="$T/recovery-ro.after"
    local ro="$MEMORY $MTD"
    local rw="$MEMORY $MTD_DATA_RW"
    local secs="${BOOT_SECONDS:-85}" mode kargs
    local ap="$OUT_DIR/qemu-wpa-ap" db="$OUT_DIR/qemu-dropbearmulti"
    if [ ! -x "$ap" ] || [ ! -x "$db" ]; then
        echo "Run build.sh qemu-ap and copy the repository's payload/bin/dropbearmulti to $db" >&2
        return 1
    fi

    flash_image "$base"
    # Sprint 2 dropped the ~531 KB embedded rescue supplicant; recovery Wi-Fi uses the
    # staged mtd5 module store (or borrows wpa_supplicant from any staged set on mtd5).
    # Empty-cache serial-only recovery is tested separately in test_store (missing mode).
    cache_fixture recovery-cache "$base" "$staged" stage "$OUT_DIR/qemu-modules.tar"
    initramfs "$fixture" "$HERE/recovery_fixture.sh" "$T/recovery-prep.cpio" \
        sh mount umount mv rm ln cp mkdir mknod cat grep sync sleep
    mkdir -p "$fixture/fixture"
    cp "$db" "$fixture/fixture/dropbearmulti"
    cp "$OUT_DIR/qemu-xattr-check" "$fixture/fixture/xattr-check"
    (cd "$fixture" && find . | cpio -o -H newc --quiet) > "$T/recovery-prep.cpio"
    rm -f "$data" "$after"
    python3 "$HERE/qemu_run.py" --log "$R/recovery-prep.log" --seconds "$secs" \
        --expect "RESULT recovery_fixture=OK" --pmemsave "$FLASH_ADDR:0x1000000:$data" -- \
        "${QEMU[@]}" -serial null -serial stdio -initrd "$T/recovery-prep.cpio" \
        -device loader,file="$staged",addr=$FLASH_ADDR,force-raw=on -append "$rw"

    recovery_initrd "$fixture" "$T/recovery-tests.cpio"

    for mode in network planned serial; do
        local save=()
        case "$mode" in
            network) kargs="$ro"; save=(--pmemsave "$FLASH_ADDR:0x1000000:$after") ;;
            planned) kargs="$rw" ;;
            serial) kargs="sprint1f.restore=1 $rw" ;;
        esac
        python3 "$HERE/qemu_run.py" --log "$R/recovery-$mode.log" --seconds "$secs" \
            --expect "recovery root ready" --send '+1:\r' \
            --send "+3:/bin/sh /fixture/check.sh $mode\r" "${save[@]}" -- \
            "${QEMU[@]}" -serial null -serial stdio -initrd "$T/recovery-tests.cpio" \
            -device loader,file="$data",addr=$FLASH_ADDR,force-raw=on -append "$kargs"
    done
    cmp "$data" "$after"
    grep -aq 'cannot mount mtd4 read-write; entering recovery' "$R/recovery-network.log"
    ! grep -aq 'Kernel panic' "$R/recovery-network.log" "$R/recovery-planned.log" "$R/recovery-serial.log"
    for result in no_data_layer recovery_wifi recovery_dhcp recovery_ssh; do
        grep -aq "^RESULT $result=OK" "$R/recovery-network.log" || return 1
    done
    grep -a '^RESULT restore_planned=OK' "$R/recovery-planned.log"
    grep -a '^RESULT restore_serial=OK' "$R/recovery-serial.log"
    # The guest log ends at a shell prompt without a newline; start a new line for ^RESULT.
    printf '\nRESULT recovery_flash_unchanged=OK\n' | tee -a "$R/recovery-network.log"
}

migration_fixture() {
    local mode="$1" source="$2" target="$3" limit="${4:-0}"
    local dir="$T/migration-fixture" initrd="$T/migration-fixture.cpio"
    initramfs "$dir" "$HERE/migration_fixture.sh" "$initrd" \
        sh mount umount mkdir rmdir mv cat ln chmod df awk dd sync sleep
    mkdir -p "$dir/fixture"
    printf '%s\n' "$mode" > "$dir/fixture/migration-mode"
    printf '%s\n' "$limit" > "$dir/fixture/migration-free-kib"
    (cd "$dir" && find . | cpio -o -H newc --quiet) > "$initrd"
    rm -f "$target"
    python3 "$HERE/qemu_run.py" --log "$R/migration-fixture-$mode-$limit.log" --seconds 45 \
        --finish-on "RESULT migration_fixture=OK" --pmemsave "$FLASH_ADDR:0x1000000:$target" -- \
        "${QEMU[@]}" -serial null -serial stdio -initrd "$initrd" \
        -device loader,file="$source",addr=$FLASH_ADDR,force-raw=on -append "$MEMORY $MTD_DATA_RW"
    grep -a '/dev/mtdblock4 ' "$R/migration-fixture-$mode-$limit.log" | tail -n 1
}

migration_normal_boot() {
    local name="$1" input="$2" check="$3" output="${4:-}"
    local log="$R/migration-$name.log"
    local save=()
    if [ -n "$output" ]; then
        rm -f "$output"
        save=(--pmemsave "$FLASH_ADDR:0x1000000:$output")
    fi
    python3 "$HERE/qemu_run.py" --log "$log" --seconds "${BOOT_SECONDS:-65}" \
        --expect "handing over to stock /sbin/init" --send '+12:\r' \
        --send "+14:$check && echo RESULT migration_$name=O\"\"K\r" \
        --finish-on "RESULT migration_$name=OK" "${save[@]}" -- \
        "${QEMU[@]}" -serial null -serial stdio \
        -device loader,file="$input",addr=$FLASH_ADDR,force-raw=on -append "$MEMORY $MTD_DATA_RW" ||
        { tail -n 28 "$log"; return 1; }
    guest_result "migration_$name" "$log"
}

migration_recovery_boot() {
    local name="$1" input="$2" output="${3:-}"
    local log="$R/migration-$name.log"
    local save=()
    if [ -n "$output" ]; then
        rm -f "$output"
        save=(--pmemsave "$FLASH_ADDR:0x1000000:$output")
    fi
    python3 "$HERE/qemu_run.py" --log "$log" --seconds "${BOOT_SECONDS:-85}" \
        --expect "recovery root ready" --send '+1:\r' --send "+3:/bin/sh /fixture/migration.sh $name\r" \
        --finish-on "RESULT migration_$name=OK" "${save[@]}" -- \
        "${QEMU[@]}" -serial null -serial stdio -initrd "$T/migration-recovery.cpio" \
        -device loader,file="$input",addr=$FLASH_ADDR,force-raw=on -append "$MEMORY $MTD_DATA_RW" ||
        { tail -n 28 "$log"; return 1; }
    if grep -aq 'handing over to stock /sbin/init' "$log"; then return 1; fi
    guest_result "migration_$name" "$log"
}

test_migration() {
    local base="$T/migration-base.bin" prepared="$T/migration-prepared.bin"
    local fixture="$T/migration-input.bin" after="$T/migration-after.bin"
    local checks='test "$(cat /data/resources/MapList.json)" = "flat map" && test -L /data/resources/dangling && test -d /data/resources/empty && test ! -e /etc/motd && test ! -e /etc/.wh.motd && test ! -e /etc/default/usbd && test ! -e /etc/default/.wh.__dir_opaque && test "$(cat /etc/default/custom)" = "opaque-only"'
    local mixed='test "$(cat /data/resources/MapList.json)" = "upper map" && test "$(cat /data/resources/unique)" = "flat-only sibling" && test "$(cat /data/resources/keep)" = "upper-only sibling"'
    local upperwh='test ! -e /etc/motd && test ! -e /etc/.wh.motd && test "$(cat /etc/default/custom)" = "opaque-only" && test ! -e /etc/default/usbd && test ! -e /opt/gone && test "$(cat /data/resources/MapList.json)" = "upper map" && test "$(cat /data/resources/keep)" = "upper-only sibling"'
    local mode
    flash_image "$base"
    cache_fixture migration-cache "$base" "$prepared" credentials "$OUT_DIR/qemu-modules.tar"
    mkdir -p "$T/migration-tests/fixture"
    cp "$HERE/migration_check.sh" "$T/migration-tests/fixture/migration.sh"
    recovery_initrd "$T/migration-tests" "$T/migration-recovery.cpio"

    for mode in ${MIGRATION_MODES:-clean mixed collision floor cut upperwh}; do
        case "$mode" in
            clean)
                migration_fixture clean "$prepared" "$fixture"
                migration_normal_boot clean "$fixture" "$checks" "$after"
                migration_normal_boot migrated "$after" "$checks"
                ;;
            mixed)
                migration_fixture mixed "$prepared" "$fixture"
                migration_normal_boot mixed "$fixture" "$mixed"
                ;;
            collision)
                migration_fixture collision "$prepared" "$fixture"
                migration_recovery_boot collision "$fixture" "$after"
                migration_normal_boot resolved "$after" "$mixed"' && test "$(cat /.k6-flat-conflicts.1/data/resources/MapList.json)" = "flat map"'
                ;;
            upperwh)
                migration_fixture upperwh "$prepared" "$fixture"
                migration_normal_boot upperwh "$fixture" "$upperwh" "$after"
                migration_normal_boot upperwh_again "$after" "$upperwh"
                # Raw-partition proof in a planned recovery boot: no marker
                # remains, whiteouts are 0:0 char devices, opaque xattr set.
                python3 "$HERE/qemu_run.py" --log "$R/migration-upperwh-raw.log" --seconds "${BOOT_SECONDS:-85}" \
                    --expect "recovery root ready" --send '+1:\r' --send "+3:/bin/sh /fixture/migration.sh upperwh_raw\r" \
                    --finish-on "RESULT migration_upperwh_raw=OK" -- \
                    "${QEMU[@]}" -serial null -serial stdio -initrd "$T/migration-recovery.cpio" \
                    -device loader,file="$after",addr=$FLASH_ADDR,force-raw=on -append "$MEMORY $MTD_DATA_RW sprint1f.restore=1"
                guest_result migration_upperwh_raw "$R/migration-upperwh-raw.log"
                ;;
            floor)
                migration_fixture floor "$prepared" "$fixture" "${MIGRATION_LOW_KIB:-124}"
                migration_recovery_boot floor "$fixture"
                # 144, not 136: translating the prepared image's existing
                # upper/ whiteouts (Hub 2's 44 opaque markers) needs ~12 KiB
                # of the headroom the fit case must leave.
                migration_fixture floor "$prepared" "$fixture" "${MIGRATION_FIT_KIB:-144}"
                migration_normal_boot floor_fit "$fixture" "$mixed"
                ;;
            cut)
                local cut_kernel="${MIGRATION_CUT_KERNEL:-$OUT_DIR/vmlinux-malta-migration-cut}"
                local cut_qemu=("${QEMU[@]}")
                cut_qemu[${#cut_qemu[@]}-1]="$cut_kernel"
                test -s "$cut_kernel"
                migration_fixture cut "$prepared" "$fixture"
                rm -f "$after"
                python3 "$HERE/qemu_run.py" --log "$R/migration-cut.log" --seconds 45 \
                    --finish-on "migration fixture: paused after one leaf" \
                    --pmemsave "$FLASH_ADDR:0x1000000:$after" -- \
                    "${cut_qemu[@]}" -serial null -serial stdio \
                    -device loader,file="$fixture",addr=$FLASH_ADDR,force-raw=on -append "$MEMORY $MTD_DATA_RW"
                if grep -aq 'handing over to stock /sbin/init' "$R/migration-cut.log"; then return 1; fi
                cmp -s "$fixture" "$after" && return 1
                migration_normal_boot resumed "$after" "$checks"
                ;;
            *) return 2 ;;
        esac
    done
}

test_recovery_ap() {
    local base="$T/recovery-ap-base.bin" prepared="$T/recovery-ap-prepared.bin"
    local fixture="$T/recovery-ap-fixture" initrd="$T/recovery-ap-fixture.cpio"
    local check='cp /data/codex/recovery_ap.sh /tmp/recovery_ap.sh && sh /tmp/recovery_ap.sh start; sleep 10; /usr/sbin/wpa_cli -p /var/run/codex_wpa_ap -i ath0 status; ifconfig ath0; pidof codex_dhcpd; pidof codex_portal; cat /cache/codex-recovery.log; /bin/busybox wget -q -O - http://192.168.76.1/ | grep -q "Harmony" && /usr/sbin/wpa_cli -p /var/run/codex_wpa_ap -i ath0 status | grep -q "^mode=AP" && ifconfig ath0 | grep -q "inet addr:192.168.76.1" && pidof codex_dhcpd >/dev/null && pidof codex_portal >/dev/null && echo RESULT recovery_ap_runtime=O""K'
    flash_image "$base"
    cache_fixture recovery-ap-cache "$base" "$prepared" credentials "$OUT_DIR/qemu-modules.tar"
    initramfs "$fixture" "$HERE/migration_fixture.sh" "$initrd" \
        sh mount umount mkdir rmdir mv cp cat ln chmod df awk dd sync sleep
    mkdir -p "$fixture/fixture"
    printf '%s\n' mixed > "$fixture/fixture/migration-mode"
    printf '%s\n' 0 > "$fixture/fixture/migration-free-kib"
    script_path="${RECOVERY_AP_SCRIPT:-$HERE/../../payload/scripts/recovery_ap.sh}"
    cp "$script_path" "$fixture/fixture/recovery_ap.sh"
    cp "$(dirname "$script_path")/../bin/codex_dhcpd" "$(dirname "$script_path")/../bin/codex_portal" "$fixture/fixture/"
    cp "$SLIM_BUSYBOX" "$fixture/fixture/busybox"
    # migration_fixture only stages data; insert the script copy before its
    # final sleep loop, or it would never run.
    python3 - "$fixture/init.real" <<'EOF'
import sys
path = sys.argv[1]
text = open(path).read()
insert = ("mkdir -p /mnt/data/upper/data/codex/bin\n"
          "cp /fixture/recovery_ap.sh /mnt/data/upper/data/codex/recovery_ap.sh\n"
          "cp /fixture/codex_dhcpd /fixture/codex_portal /mnt/data/upper/data/codex/bin/\n"
          "mkdir -p /mnt/data/upper/bin && cp /fixture/busybox /mnt/data/upper/bin/busybox && chmod 755 /mnt/data/upper/bin/busybox\n"
          "chmod 755 /mnt/data/upper/data/codex/recovery_ap.sh /mnt/data/upper/data/codex/bin/codex_dhcpd /mnt/data/upper/data/codex/bin/codex_portal\n")
anchor = "cd /\numount /mnt/data"
assert anchor in text
open(path, "w").write(text.replace(anchor, insert + anchor))
EOF
    (cd "$fixture" && find . | cpio -o -H newc --quiet) > "$initrd"
    rm -f "$T/recovery-ap-input.bin"
    python3 "$HERE/qemu_run.py" --log "$R/recovery-ap-fixture.log" --seconds 45 \
        --finish-on "RESULT migration_fixture=OK" --pmemsave "$FLASH_ADDR:0x1000000:$T/recovery-ap-input.bin" -- \
        "${QEMU[@]}" -serial null -serial stdio -initrd "$initrd" \
        -device loader,file="$prepared",addr=$FLASH_ADDR,force-raw=on -append "$MEMORY $MTD_DATA_RW"
    python3 "$HERE/qemu_run.py" --log "$R/recovery-ap.log" --seconds "${BOOT_SECONDS:-80}" \
        --expect "handing over to stock /sbin/init" --send '+18:\r' \
        --send "+22:$check\r" --finish-on "RESULT recovery_ap_runtime=OK" -- \
        "${QEMU[@]}" -serial null -serial stdio \
        -device loader,file="$T/recovery-ap-input.bin",addr=$FLASH_ADDR,force-raw=on -append "$MEMORY $MTD_DATA_RW"
    guest_result recovery_ap_runtime "$R/recovery-ap.log"
}

test_store() {
    local base="$T/store-base.bin" one="$T/store-one.bin" two="$T/store-two.bin"
    local id next fixture="$T/store-bundle" mode flash log modules rescue_modules
    local secs="${BOOT_SECONDS:-85}"
    id=$(cat "$OUT_DIR/qemu-module-id")
    modules=$(tar -xOf "$OUT_DIR/qemu-modules.tar" "$id/load.list" | wc -l)
    # build.sh snapshots rescue.list (the embedded recovery set in the image)
    # before appending the Malta pimento test modules to load.list, so the
    # embedded set is the module set minus those two test-rig modules.
    rescue_modules=$(tar -xOf "$OUT_DIR/qemu-modules.tar" "$id/load.list" | grep -vc '^harmony_pimento')
    flash_image "$base"
    cache_fixture store-stage-first "$base" "$one" credentials "$OUT_DIR/qemu-modules.tar"

    # A second internally consistent set, with the same module inode but a
    # different supplicant. The old image must continue to select its own ID.
    rm -rf "$fixture"
    mkdir -p "$fixture"
    tar -xf "$OUT_DIR/qemu-modules.tar" -C "$fixture"
    (
        cd "$fixture/$id"
        printf 'next set\n' >> wpa_supplicant
        { xargs sha256sum < load.list; sha256sum load.list wpa_supplicant; } > SHA256SUMS
    )
    next=$(sha256sum "$fixture/$id/SHA256SUMS" | cut -d ' ' -f1)
    test "$next" != "$id"
    mv "$fixture/$id" "$fixture/$next"
    tar -C "$fixture" -cf "$T/qemu-next-modules.tar" "$next"

    for mode in clean previous; do
        flash="$one"
        if [ "$mode" = previous ]; then
            cache_fixture store-stage-next "$one" "$two" stage "$T/qemu-next-modules.tar"
            flash="$two"
        fi
        log="$R/store-$mode.log"
        python3 "$HERE/qemu_run.py" --log "$log" --seconds "$secs" \
            --expect "handing over to stock /sbin/init" --send '+20:\r' \
            --send '+22:test -d /sys/module/cfg80211 && test -d /sys/module/mac80211 && test -d /sys/module/mac80211_hwsim && ! grep -q "mtdblock5 " /proc/mounts && test -f /ram/codex-wpa3-capable && echo RESULT cache_boot=O""K\r' -- \
            "${QEMU[@]}" -serial null -serial stdio \
            -device loader,file="$flash",addr=$FLASH_ADDR,force-raw=on -append "$MEMORY $MTD_BOTH_RW"
        grep -aF "module store $id verified on mtd5 ($modules modules)" "$log"
        guest_result cache_boot "$log"
    done

    recovery_initrd "$fixture" "$T/cache-tests.cpio"
    # No valid store: corrupted file, mislabeled set, and no store at all on mtd5.
    # For damage/mismatch, a second staged set remains on mtd5 so embedded recovery
    # borrows its wpa_supplicant and brings up Wi-Fi + DHCP + SSH. For missing (empty
    # mtd5), Sprint 2's removal of the ~531 KB embedded supplicant makes recovery
    # explicitly serial-only while PID 1 stays alive with /rescue modules loaded.
    for mode in damage mismatch missing; do
        local check_arg=cache
        [ "$mode" = missing ] && check_arg=cache-missing
        flash="$T/store-$mode.bin"
        cache_fixture "store-make-$mode" "$two" "$flash" "$mode"
        log="$R/store-$mode.log"
        python3 "$HERE/qemu_run.py" --log "$log" --seconds "$secs" \
            --expect "recovery root ready" --send '+1:\r' \
            --send "+3:/bin/sh /fixture/check.sh $check_arg\r" -- \
            "${QEMU[@]}" -serial null -serial stdio -initrd "$T/cache-tests.cpio" \
            -device loader,file="$flash",addr=$FLASH_ADDR,force-raw=on -append "$MEMORY $MTD_BOTH_RW"
        grep -aF "refused module store: missing, damaged or mismatched set $id" "$log"
        grep -aF 'using embedded Wi-Fi recovery' "$log"
        grep -aE "embedded recovery: ($rescue_modules) of \1 modules loaded from /rescue" "$log"
        ! grep -aq 'module .* failed' "$log" || return 1
        ! grep -aq 'verified on mtd5\|handing over to stock\|Kernel panic' "$log" || return 1
        if [ "$mode" = missing ]; then
            grep -aF 'recovery: no WPA2 supplicant available (mtd5 has no staged set)' "$log"
            for result in no_data_layer rescue_modules recovery_serial_only; do
                guest_result "$result" "$log"
            done
        else
            for result in no_data_layer rescue_modules recovery_wifi recovery_dhcp recovery_ssh; do
                guest_result "$result" "$log"
            done
        fi
    done
    ! grep -aq 'invalid module store file' "$R/store-missing.log"
    grep -aF 'invalid module store file: wpa_supplicant' "$R/store-damage.log"
    ! grep -aq 'invalid module store file' "$R/store-mismatch.log"
}

test_capacity() {
    flash_image "$T/capacity-base.bin"
    cache_fixture store-capacity "$T/capacity-base.bin" "$T/capacity-after.bin" capacity \
        "$BACKUP/legacy-modules.tar" "$OUT_DIR/k6s1e-modules.tar"
    guest_result unchanged_modules_share_inodes "$R/store-capacity.log"
    guest_result data_has_1536_KiB_free "$R/store-capacity.log"
}

test_mtd_rw() {  # tools/mtd-rw (malta build, tools/mtd-rw/build.sh malta) on read-only data/cache
    local base="$T/mtdrw-base.bin" staged="$T/mtdrw-staged.bin" verified="$T/mtdrw-verified.bin"
    local mode fixture initrd in out m="$OUT_DIR/sprint1g/mtd-rw"
    flash_image "$base"
    for mode in stage verify; do
        fixture="$T/mtdrw-$mode" initrd="$T/mtdrw-$mode.cpio"
        initramfs "$fixture" "$HERE/mtd_rw_fixture.sh" "$initrd" \
            sh mount umount mkdir rm ln cp cat grep sed dmesg df sync sleep printf cut chroot dd md5sum
        mkdir -p "$fixture/fixture/sets"
        printf '%s\n' "$mode" > "$fixture/fixture/mode"
        cp "$OUT_DIR/qemu-module-id" "$fixture/fixture/expected-id"
        cp "$OUT_DIR/k6-stage" "$HERE/../tools/stage-module-set.sh" "$fixture/fixture/"
        cp "$m/mtd-rw-malta.ko" "$fixture/fixture/mtd-rw.ko"
        cp "$m/mtd-rw-malta-corrupt.ko" "$fixture/fixture/mtd-rw-corrupt.ko"
        cp "$SLIM_BUSYBOX" "$fixture/fixture/busybox"
        tar -C "$fixture/fixture/sets" -xf "$OUT_DIR/qemu-modules.tar"
        (cd "$fixture" && find . | cpio -o -H newc --quiet) > "$initrd"
        in="$base" out="$staged"
        [ "$mode" = verify ] && in="$staged" out="$verified"
        rm -f "$out"
        python3 "$HERE/qemu_run.py" --log "$R/mtdrw-$mode.log" --seconds "${BOOT_SECONDS:-40}" \
            --expect "RESULT mtd_rw_fixture=OK" --pmemsave "$FLASH_ADDR:0x1000000:$out" -- \
            "${QEMU[@]}" -serial null -serial stdio -initrd "$initrd" \
            -device loader,file="$in",addr=$FLASH_ADDR,force-raw=on -append "$MEMORY $MTD"
    done
    for result in mismatch_refused only_mtd5_unlocked corrupt_input_refused staged_under_mtd_rw; do
        guest_result "$result" "$R/mtdrw-stage.log"
    done
    guest_result readonly_reverify "$R/mtdrw-verify.log"
    cmp "$staged" "$verified"
    paste <(part_sums "$base") <(part_sums "$staged") | awk '{ print $1, ($3 == $7 ? "unchanged" : "CHANGED") }' |
        tee "$R/mtdrw-partitions.txt"
    [ "$(grep -c CHANGED "$R/mtdrw-partitions.txt")" = 1 ] && grep -q '^mtd5 CHANGED' "$R/mtdrw-partitions.txt"
    echo 'RESULT mtd_rw_only_mtd5_changed=OK'
}

# Night mode (#279). The module set carries harmony_pimento_qemu (stand-in GPIOs) and the Hub's
# harmony_pimento, both loaded by the real /init. Boot 1 drives the driver's sysfs files from the
# guest shell and saves night_mode.conf as Melodious does; boot 2 must come up with night mode
# already on, before any hal write (the /init log line, then the sysfs value); boot 3 starts from
# a conf holding 0 and must come up with the light normal. The typed checks print O""K so a
# wrapped echo of the command can never pass for the result.
test_night() {
    local secs="${BOOT_SECONDS:-150}"
    local kargs="mem=64M console=ttyS1 $MTD_DATA_RW rdinit=/init"
    local find='P=$(for d in /sys/class/input/input*; do [ "$(cat $d/name)" = Pimento ] && echo $d; done); L=/sys/devices/pimento_qemu/lit'
    local all='0 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15'
    flash_image "$T/flash-night-base.bin"
    cache_fixture night-cache "$T/flash-night-base.bin" "$T/flash-night1.bin" stage "$OUT_DIR/qemu-modules.tar"
    rm -f "$T"/flash-night{1,2,3}.after
    python3 "$HERE/qemu_run.py" --log "$R/night-boot1.log" --seconds "$secs" \
        --expect "handing over to stock /sbin/init" --finish-on "RESULT night_boot1_done=OK" \
        --send '+20:\r' --send "+22:$find; ls \$P/night_mode \$P/led_find \$P/led_shown \$P/led \$L > /dev/null && echo RESULT driver_files=O\"\"K\\r" \
        --send "+24:ok=1; for v in $all; do echo \$v > \$P/led; [ \"\$(cat \$P/led_shown)\" = \$v ] || ok=0; done; [ \$ok = 1 ] && [ \"\$(cat \$P/night_mode)\" = 0 ] && echo RESULT normal_identity=O\"\"K\\r" \
        --send "+26:echo 1 > \$P/night_mode; ok=1; for v in $all; do echo \$v > \$P/led; case \" 1 3 10 15 \" in *\" \$v \"*) w=\$v;; *) w=0;; esac; [ \"\$(cat \$P/led_shown)\" = \$w ] || ok=0; done; [ \$ok = 1 ] && [ \"\$(cat \$P/night_mode)\" = 1 ] && echo RESULT night_table=O\"\"K\\r" \
        --send "+28:echo 4 > \$P/led; sleep 1; a=\$(cat \$L); echo 6 > \$P/led; echo 9 > \$P/led; sleep 2; b=\$(cat \$L); [ \"\$a\" = \"\$b\" ] && case \"\$a\" in \"red=dark green=dark\"*) echo RESULT night_dark_steady=O\"\"K;; esac\\r" \
        --send "+30:echo 1 > \$P/led; sleep 1; case \"\$(cat \$L)\" in \"red=lit green=dark\"*) echo RESULT night_error_red=O\"\"K;; esac\\r" \
        --send "+32:echo 3 > \$P/led; a=\$(cat \$L); sleep 2; b=\$(cat \$L); [ \"\$a\" != \"\$b\" ] && echo RESULT night_pairing_blinks=O\"\"K\\r" \
        --send "+34:echo 4 > \$P/led; echo 3 > \$P/led_find; [ \"\$(cat \$P/led_shown)\" = 3 ] && [ \"\$(cat \$P/led_find)\" = 3 ] && a=\$(cat \$L) && sleep 2 && b=\$(cat \$L) && [ \"\$a\" != \"\$b\" ] && echo RESULT find_bypass=O\"\"K\\r" \
        --send "+36:echo 9 > \$P/led; [ \"\$(cat \$P/led_shown)\" = 3 ] && echo RESULT find_wins_over_hal=O\"\"K\\r" \
        --send "+38:echo 0 > \$P/led_find; [ \"\$(cat \$P/led_shown)\" = 0 ] && [ \"\$(cat \$P/led_find)\" = 0 ] && echo RESULT find_cancel=O\"\"K\\r" \
        --send "+40:echo 3 > \$P/led_find; sleep 12; [ \"\$(cat \$P/led_find)\" = 0 ] && [ \"\$(cat \$P/led_shown)\" = 0 ] && echo RESULT find_expires=O\"\"K\\r" \
        --send "+42:echo 4 > \$P/led; echo 0 > \$P/night_mode; [ \"\$(cat \$P/led_shown)\" = 4 ] && [ \"\$(cat \$P/led)\" = 4 ] && case \"\$(cat \$L)\" in \"red=dark green=lit\"*) echo RESULT restore_on_off=O\"\"K;; esac\\r" \
        --send "+44:echo 16 > \$P/led_find 2> /dev/null || echo RESULT find_rejects_16=O\"\"K\\r" \
        --send "+46:mkdir -p /data/codex && echo 1 > /data/codex/night_mode.conf && echo RESULT conf_written=O\"\"K; echo RESULT night_boot1_done=O\"\"K\\r" \
        --pmemsave "$FLASH_ADDR:0x1000000:$T/flash-night1.after" -- \
        "${QEMU[@]}" -serial null -serial stdio \
        -device loader,file="$T/flash-night1.bin",addr=$FLASH_ADDR,force-raw=on -append "$kargs"
    python3 "$HERE/qemu_run.py" --log "$R/night-boot2.log" --seconds "$secs" \
        --expect "handing over to stock /sbin/init" --finish-on "RESULT night_boot2_done=OK" \
        --send '+20:\r' \
        --send "+22:$find; [ \"\$(cat \$P/night_mode)\" = 1 ] && echo RESULT persisted_night_mode=O\"\"K\\r" \
        --send "+24:echo 4 > \$P/led; echo 6 > \$P/led; [ \"\$(cat \$P/led_shown)\" = 0 ] && case \"\$(cat \$L)\" in \"red=dark green=dark\"*) echo RESULT persisted_dark=O\"\"K;; esac\\r" \
        --send "+26:echo 1 > \$P/led; [ \"\$(cat \$P/led_shown)\" = 1 ] && echo RESULT persisted_error_red=O\"\"K\\r" \
        --send "+28:echo 0 > /data/codex/night_mode.conf && echo RESULT conf_cleared=O\"\"K; echo RESULT night_boot2_done=O\"\"K\\r" \
        --pmemsave "$FLASH_ADDR:0x1000000:$T/flash-night2.after" -- \
        "${QEMU[@]}" -serial null -serial stdio \
        -device loader,file="$T/flash-night1.after",addr=$FLASH_ADDR,force-raw=on -append "$kargs"
    python3 "$HERE/qemu_run.py" --log "$R/night-boot3.log" --seconds "$secs" \
        --expect "handing over to stock /sbin/init" --finish-on "RESULT night_boot3_done=OK" \
        --send '+20:\r' \
        --send "+22:$find; [ \"\$(cat \$P/night_mode)\" = 0 ] && echo RESULT conf_zero_is_off=O\"\"K\\r" \
        --send "+24:echo 4 > \$P/led; [ \"\$(cat \$P/led_shown)\" = 4 ] && case \"\$(cat \$L)\" in \"red=dark green=lit\"*) echo RESULT normal_light_after_off=O\"\"K;; esac; echo RESULT night_boot3_done=O\"\"K\\r" \
        --pmemsave "$FLASH_ADDR:0x1000000:$T/flash-night3.after" -- \
        "${QEMU[@]}" -serial null -serial stdio \
        -device loader,file="$T/flash-night2.after",addr=$FLASH_ADDR,force-raw=on -append "$kargs"
    # the guest log ends at a shell prompt without a newline: start a new line for ^RESULT
    printf '\n' >> "$R/night-boot3.log"
    python3 - "$T/flash-night1.after" "$T/flash-night3.after" <<'EOF' | tee -a "$R/night-boot3.log"
import sys
a, b = open(sys.argv[1], 'rb').read(), open(sys.argv[2], 'rb').read()
parts = [(0x0, 0x10000), (0x10000, 0xf0000), (0x100000, 0xf0000), (0x1f0000, 0x400000),
         (0x5f0000, 0x500000), (0xaf0000, 0x500000), (0xff0000, 0x10000)]
changed = [i for i, (o, s) in enumerate(parts) if a[o:o + s] != b[o:o + s]]
print(f"RESULT night_only_data_changed={'OK' if changed == [4] else 'NO ' + str(changed)}")
EOF
    grep -aE '^RESULT |sprint1c-init: (night|ERROR: cannot enable)' "$R/night-boot1.log" "$R/night-boot2.log" "$R/night-boot3.log"
    local r
    for r in driver_files normal_identity night_table night_dark_steady night_error_red night_pairing_blinks \
             find_bypass find_wins_over_hal find_cancel find_expires restore_on_off find_rejects_16 conf_written; do
        grep -aq "^RESULT $r=OK" "$R/night-boot1.log" || { echo "FAIL: $r" >&2; return 1; }
    done
    for r in persisted_night_mode persisted_dark persisted_error_red conf_cleared; do
        grep -aq "^RESULT $r=OK" "$R/night-boot2.log" || { echo "FAIL: $r" >&2; return 1; }
    done
    grep -aq 'night mode on (the front light shows errors and pairing only)' "$R/night-boot2.log" ||
        { echo "FAIL: /init did not apply night mode in boot 2" >&2; return 1; }
    for r in conf_zero_is_off normal_light_after_off night_only_data_changed; do
        grep -aq "^RESULT $r=OK" "$R/night-boot3.log" || { echo "FAIL: $r" >&2; return 1; }
    done
    grep -aq 'night mode on' "$R/night-boot1.log" "$R/night-boot3.log" && { echo "FAIL: night mode applied without a conf" >&2; return 1; }
    echo 'RESULT night_mode_all=OK'
}

test_wifi3() {  # WPA3/PMF on mac80211_hwsim with the wolfSSL supplicant from the
    # Malta module set: legacy WPA2 (stock-shaped config), transition AP
    # (station must pick SAE+PMF), WPA3-only APs (H2E and hunting-and-pecking
    # only), and a strict WPA3 station against a WPA2 AP (must not downgrade).
    # Each case proves association, DHCP and traffic in the guest
    # (wifi3_check.sh). The station configs are the config writers' exact
    # output; tools/wifi3-test pins the same bytes on the host.
    local fixture="$T/wifi3-fixture" initrd="$T/wifi3.cpio"
    # build.sh qemu-ap builds the fixture supplicant plus a real wpa_cli
    # (2.11 has no argv0 multi-call); the shipped module-store binary is
    # the same supplicant code without the CLI binary beside it.
    [ -x "$OUT_DIR/qemu-wpa-ap" ] && [ -x "$OUT_DIR/qemu-wpa-cli" ] || { echo "Run build.sh qemu-ap first (needs $OUT_DIR/qemu-wpa-ap and qemu-wpa-cli)" >&2; return 1; }
    initramfs_recovery "$fixture" "$HERE/wifi3_check.sh" "$initrd" \
        sh mount mkdir cat chmod sleep insmod ifconfig grep killall ping udhcpc udhcpd rm seq poweroff ip arp tail iwconfig brctl sed nc wget printf
    mkdir -p "$fixture/fixture"
    cp "$OUT_DIR/qemu-wpa-ap" "$fixture/fixture/wpa_supplicant"
    cp "$OUT_DIR/qemu-wpa-cli" "$fixture/fixture/wpa_cli"
    chmod 755 "$fixture/fixture/wpa_supplicant" "$fixture/fixture/wpa_cli"
    # Optional recovery-hotspot binaries: drop the product codex_portal and
    # codex_dhcpd in out/ to enable the recovery case (see wifi3_check.sh).
    for bin in codex_portal codex_dhcpd; do
        if [ -f "$OUT_DIR/$bin" ]; then
            cp "$OUT_DIR/$bin" "$fixture/fixture/$bin"
            chmod 755 "$fixture/fixture/$bin"
        fi
    done
    cat > "$fixture/fixture/udhcpc.script" <<'EOF'
#!/bin/sh
case "$1" in
    bound|renew)
        ifconfig "$interface" "$ip" netmask "${subnet:-255.255.255.0}" up
        ;;
esac
exit 0
EOF
    chmod 755 "$fixture/fixture/udhcpc.script"
    cat > "$fixture/fixture/udhcpd.conf" <<'EOF'
start 192.0.2.10
end 192.0.2.10
interface wlan1
option subnet 255.255.255.0
pidfile /var/run/udhcpd.pid
lease_file /tmp/udhcpd.leases
EOF
    cat > "$fixture/fixture/ap-wpa2.conf" <<'EOF'
ctrl_interface=/var/run/wpa_ap
network={
	ssid="WPA2Net"
	mode=2
	frequency=2412
	proto=RSN
	key_mgmt=WPA-PSK
	pairwise=CCMP
	group=CCMP
	psk="fixture-pass-1"
}
EOF
    cat > "$fixture/fixture/sta-wpa2.conf" <<'EOF'
ctrl_interface=/var/run/wpa_sta
ap_scan=1

network={
	ssid="WPA2Net"
	key_mgmt=WPA-PSK
	psk="fixture-pass-1"
}
EOF
    cat > "$fixture/fixture/ap-transition.conf" <<'EOF'
ctrl_interface=/var/run/wpa_ap
network={
	ssid="TransNet"
	mode=2
	frequency=2412
	proto=RSN
	key_mgmt=WPA-PSK SAE
	ieee80211w=1
	pairwise=CCMP
	group=CCMP
	psk="fixture-pass-1"
}
EOF
    cat > "$fixture/fixture/sta-transition.conf" <<'EOF'
ctrl_interface=/var/run/wpa_sta
ap_scan=1
sae_pwe=2
sae_check_mfp=1

network={
	ssid="TransNet"
	proto=RSN
	key_mgmt=WPA-PSK SAE
	ieee80211w=1
	psk="fixture-pass-1"
}
EOF
    cat > "$fixture/fixture/ap-wpa3.conf" <<'EOF'
ctrl_interface=/var/run/wpa_ap
sae_pwe=2
network={
	ssid="WPA3Net"
	mode=2
	frequency=2412
	proto=RSN
	key_mgmt=SAE
	ieee80211w=2
	pairwise=CCMP
	group=CCMP
	sae_password="fixture-pass-1"
}
EOF
    cat > "$fixture/fixture/ap-wpa3hunting.conf" <<'EOF'
ctrl_interface=/var/run/wpa_ap
sae_pwe=0
network={
	ssid="HuntNet"
	mode=2
	frequency=2412
	proto=RSN
	key_mgmt=SAE
	ieee80211w=2
	pairwise=CCMP
	group=CCMP
	sae_password="fixture-pass-1"
}
EOF
    cat > "$fixture/fixture/sta-wpa3.conf" <<'EOF'
ctrl_interface=/var/run/wpa_sta
ap_scan=1
sae_pwe=2

network={
	ssid="WPA3Net"
	proto=RSN
	key_mgmt=SAE
	ieee80211w=2
	sae_password="fixture-pass-1"
}
EOF
    cat > "$fixture/fixture/sta-wpa3hunting.conf" <<'EOF'
ctrl_interface=/var/run/wpa_sta
ap_scan=1
sae_pwe=2

network={
	ssid="HuntNet"
	proto=RSN
	key_mgmt=SAE
	ieee80211w=2
	sae_password="fixture-pass-1"
}
EOF
    (cd "$fixture" && find . | cpio -o -H newc --quiet) > "$initrd"
    python3 "$HERE/qemu_run.py" --log "$R/wifi3.log" --seconds "${BOOT_SECONDS:-420}" \
        --finish-on "RESULT wifi3_done=OK" -- \
        "${QEMU[@]}" -serial null -serial stdio -initrd "$initrd" \
        -append "$MEMORY $MTD"
    local result
    for result in wpa2 transition wpa3 wpa3hunting strict_refused; do
        guest_result "wifi3_$result" "$R/wifi3.log" || return 1
    done
    guest_result wifi3_recovery "$R/wifi3.log" || grep -aq '^RESULT wifi3_recovery=SKIP$' "$R/wifi3.log" || return 1
    grep -aE '^(RESULT wifi3_|CASE )' "$R/wifi3.log"
}

test_wifi5g() {  # Two-radio proof for the 5 GHz USB Wi-Fi userspace
    # (docs/USB_5GHZ_WIFI.md): the product usb_port_service.sh promotion and
    # fallback guard plus recovery_ap.sh, on three hwsim radios (AP, built-in,
    # dongle). No kernel change: radios=3 is a module parameter of the
    # mac80211_hwsim module already in the rescue set.
    local fixture="$T/wifi5g-fixture" initrd="$T/wifi5g.cpio"
    local repo_root usb_src rec_src
    repo_root="$(cd "$HERE/../../.." && pwd)"
    [ -s "$KERNEL" ] || { echo "wifi5g: $KERNEL missing (run build.sh malta first)" >&2; return 1; }
    [ -s "$BUSYBOX" ] || { echo "wifi5g: $BUSYBOX missing (run build.sh busybox first)" >&2; return 1; }
    [ -x "$OUT_DIR/qemu-wpa-ap" ] && [ -x "$OUT_DIR/qemu-wpa-cli" ] || { echo "wifi5g: run build.sh qemu-ap first (needs $OUT_DIR/qemu-wpa-ap and qemu-wpa-cli)" >&2; return 1; }
    # Product scripts staged into $OUT_DIR on the host by docker.sh (the ble
    # gate's codex_ble pattern): only this tree is mounted in the container,
    # so $repo_root/payload does not exist there. The repo copy is the
    # fallback for a host run; neither present is a loud failure, never a
    # skip dressed as success.
    usb_src="$OUT_DIR/usb_port_service.sh"
    [ -f "$usb_src" ] || usb_src="$repo_root/payload/scripts/usb_port_service.sh"
    [ -f "$usb_src" ] || { echo "wifi5g: usb_port_service.sh missing (staged $OUT_DIR/usb_port_service.sh and repo $repo_root/payload/scripts/usb_port_service.sh both absent; run via docker.sh, which stages it into out/ on the host)" >&2; return 1; }
    rec_src="$OUT_DIR/recovery_ap.sh"
    [ -f "$rec_src" ] || rec_src="$repo_root/payload/scripts/recovery_ap.sh"
    [ -f "$rec_src" ] || { echo "wifi5g: recovery_ap.sh missing (staged $OUT_DIR/recovery_ap.sh and repo $repo_root/payload/scripts/recovery_ap.sh both absent; run via docker.sh, which stages it into out/ on the host)" >&2; return 1; }
    initramfs_recovery "$fixture" "$HERE/wifi5g_check.sh" "$initrd" \
        sh mount mkdir cat chmod sleep insmod ifconfig grep killall udhcpc udhcpd rm seq poweroff ip pidof date wc tr cut awk sed brctl iwconfig cp mv ln sync true dirname basename readlink expr touch which ls tail
    mkdir -p "$fixture/fixture"
    cp "$OUT_DIR/qemu-wpa-ap" "$fixture/fixture/wpa_supplicant"
    cp "$OUT_DIR/qemu-wpa-cli" "$fixture/fixture/wpa_cli"
    cp "$usb_src" "$rec_src" "$fixture/fixture/"
    chmod 755 "$fixture/fixture/wpa_supplicant" "$fixture/fixture/wpa_cli" \
        "$fixture/fixture/usb_port_service.sh" "$fixture/fixture/recovery_ap.sh"
    # Optional recovery-hotspot binaries (the recovery case checks the AP
    # mode and SSID either way; dhcpd/portal are exercised when present).
    for bin in codex_portal codex_dhcpd; do
        if [ -f "$OUT_DIR/$bin" ]; then
            cp "$OUT_DIR/$bin" "$fixture/fixture/$bin"
            chmod 755 "$fixture/fixture/$bin"
        fi
    done
    cat > "$fixture/fixture/udhcpc.script" <<'EOF'
#!/bin/sh
case "$1" in
    bound|renew)
        ifconfig "$interface" "$ip" netmask "${subnet:-255.255.255.0}" up
        ;;
esac
exit 0
EOF
    chmod 755 "$fixture/fixture/udhcpc.script"
    cat > "$fixture/fixture/udhcpd.conf" <<'EOF'
start 192.0.2.10
end 192.0.2.20
interface wlan1
option subnet 255.255.255.0
pidfile /var/run/udhcpd.pid
lease_file /tmp/udhcpd.leases
EOF
    cat > "$fixture/fixture/ap.conf" <<'EOF'
ctrl_interface=/var/run/wpa_ap
network={
	ssid="Wifi5Net"
	mode=2
	frequency=2412
	proto=RSN
	key_mgmt=WPA-PSK
	pairwise=CCMP
	group=CCMP
	psk="fixture-pass-1"
}
EOF
    cat > "$fixture/fixture/probe.conf" <<'EOF'
ctrl_interface=/var/run/wpa_probe
ap_scan=1

network={
	ssid="Wifi5Net"
	key_mgmt=WPA-PSK
	psk="fixture-pass-1"
}
EOF
    cat > "$fixture/fixture/sta.conf" <<'EOF'
ctrl_interface=/var/run/wpa_supplicant
ap_scan=1

network={
	ssid="Wifi5Net"
	key_mgmt=WPA-PSK
	psk="fixture-pass-1"
}
EOF
    (cd "$fixture" && find . | cpio -o -H newc --quiet) > "$initrd"
    python3 "$HERE/qemu_run.py" --log "$R/wifi5g.log" --seconds "${BOOT_SECONDS:-420}" \
        --finish-on "RESULT wifi5g_done=OK" -- \
        "${QEMU[@]}" -serial null -serial stdio -initrd "$initrd" \
        -append "$MEMORY $MTD"
    local result
    for result in absent promote fallback recovery; do
        guest_result "wifi5g_$result" "$R/wifi5g.log" || return 1
    done
    grep -aE '^(RESULT wifi5g_|builtin=)' "$R/wifi5g.log"
}

test_oneslot() {
    local loader="$OUT_DIR/vmlinux-malta-loader"
    local hub_loader="$OUT_DIR/harmony-hub-loader.uImage"
    local mtdflash_bin="$OUT_DIR/mtdflash"
    local stage2_tar="$OUT_DIR/qemu-stage2.tar"
    local stage2_id base="$T/oneslot-base.bin" flashed="$T/oneslot-flashed.bin"
    local staged="$T/oneslot-staged.bin" boot1_after="$T/oneslot-boot1.after"
    local boot2_after="$T/oneslot-boot2.after" corrupt="$T/oneslot-corrupt.bin"
    local fallback="$T/oneslot-fallback.bin"
    local loader_qemu=("${QEMU[@]}")
    local kargs="mem=64M console=ttyS1 $MTD_DATA_RW rdinit=/init"
    local find_p='P=$(for d in /sys/class/input/input*; do [ "$(cat $d/name)" = Pimento ] && echo $d; done); L=/sys/devices/pimento_qemu/lit'
    local secs="${BOOT_SECONDS:-110}"

    [ -s "$loader" ] || { echo "Run build.sh malta-loader first" >&2; return 1; }
    [ -s "$stage2_tar" ] || { echo "Run build.sh malta first" >&2; return 1; }
    [ -s "$hub_loader" ] || { echo "Run build.sh loader first" >&2; return 1; }
    [ -x "$mtdflash_bin" ] || { echo "Run build.sh mtdflash first" >&2; return 1; }
    stage2_id=$(cat "$OUT_DIR/qemu-stage2-id")
    loader_qemu[${#loader_qemu[@]}-1]="$loader"
    flash_image "$base"

    # 1. Prove mtdflash header-last ordering + cut-before-header safety (host NOR mock of exact
    #    tools/mtdflash.c), verify production MIPS mtdflash enforces its NOR guard on phram, and
    #    stage qemu-modules + qemu-stage2 onto mtd5 while leaving mtd2 (stock 2.6.31) untouched.
    cc -Wall -Wextra -Werror -o "$T/mtdflash_test" "$HERE/../tests/mtdflash_test.c"
    "$T/mtdflash_test" | tee "$R/oneslot-mtdflash-host.log"
    grep -q '^ok: mtdflash header-last write ordering' "$R/oneslot-mtdflash-host.log"

    local mf_dir="$T/oneslot-mtdflash" mf_cpio="$T/oneslot-mtdflash.cpio"
    initramfs "$mf_dir" "$HERE/cache_fixture.sh" "$mf_cpio" \
        sh mount umount mkdir rm cp cat grep awk df sync sleep ln realpath mktemp flock rmdir mv
    mkdir -p "$mf_dir/fixture/sets" "$mf_dir/fixture/stage2"
    cp "$mtdflash_bin" "$mf_dir/fixture/mtdflash"
    cp "$hub_loader" "$mf_dir/fixture/loader.uImage"
    cp "$OUT_DIR/k6-stage" "$HERE/../tools/stage-module-set.sh" "$HERE/../tools/stage-stage2.sh" "$mf_dir/fixture/"
    tar -C "$mf_dir/fixture/sets" -xf "$OUT_DIR/qemu-modules.tar"
    tar -C "$mf_dir/fixture/stage2" -xf "$stage2_tar"
    cat > "$mf_dir/init" <<'INIT'
#!/bin/sh
set -eu
export PATH=/bin BUSYBOX=/bin/busybox
mount -t proc proc /proc
mount -t sysfs sysfs /sys
mount -t devtmpfs dev /dev
# Production mtdflash strictly requires MTD_NORFLASH and refuses phram (MTD_RAM).
if /fixture/mtdflash write kernel /fixture/loader.uImage; then
    echo "ERROR: mtdflash unexpectedly accepted non-NOR phram" >&2
    exit 1
fi
echo "RESULT oneslot_mtdflash_nor_guard=OK"
for s in /fixture/sets/*; do
    /fixture/k6-stage /fixture/stage-module-set.sh "$s"
done
for b in /fixture/stage2/*; do
    /fixture/k6-stage /fixture/stage-stage2.sh "$b"
done
echo "RESULT oneslot_prep=OK"
while :; do sleep 60; done
INIT
    chmod 755 "$mf_dir/init"
    (cd "$mf_dir" && find . | cpio -o -H newc --quiet) > "$mf_cpio"
    rm -f "$staged"
    python3 "$HERE/qemu_run.py" --log "$R/oneslot-prep.log" --seconds 60 \
        --finish-on "RESULT oneslot_prep=OK" --pmemsave "$FLASH_ADDR:0x1000000:$staged" -- \
        "${QEMU[@]}" -serial null -serial stdio -initrd "$mf_cpio" \
        -device loader,file="$base",addr=$FLASH_ADDR,force-raw=on -append "$MEMORY $MTD_BOTH_RW"
    guest_result oneslot_mtdflash_nor_guard "$R/oneslot-prep.log"
    guest_result oneslot_prep "$R/oneslot-prep.log"
    python3 - "$base" "$staged" <<'PY'
import sys
a, b = open(sys.argv[1], 'rb').read(), open(sys.argv[2], 'rb').read()
# Only mtd5 (cache) may change during staging; mtd0/1/2/3/4/6 stay byte-identical to stock.
for name, off, sz in [('mtd0', 0x0, 0x10000), ('mtd1', 0x10000, 0xf0000),
                      ('mtd2', 0x100000, 0xf0000), ('mtd3', 0x1f0000, 0x400000),
                      ('mtd4', 0x5f0000, 0x500000), ('mtd6', 0xff0000, 0x10000)]:
    assert a[off:off+sz] == b[off:off+sz], f'{name} unexpectedly changed during one-slot staging'
print('RESULT oneslot_mtd2_untouched_stage=OK')
PY

    # 2. Boot 1 via one-slot Malta kexec trampoline -> stage-2 6.18 -> stock /sbin/init (rw + night mode).
    rm -f "$boot1_after" "$boot2_after"
    python3 "$HERE/qemu_run.py" --log "$R/oneslot-boot1.log" --seconds "$secs" \
        --expect "handing over to stock /sbin/init" --finish-on "RESULT oneslot_boot1_done=OK" \
        --send '+18:\r' \
        --send "+20:echo k6-oneslot-rw > /etc/k6-oneslot-rw && $find_p; echo 1 > \$P/night_mode; echo 4 > \$P/led; [ \"\$(cat \$P/led_shown)\" = 0 ] && case \"\$(cat \$L)\" in \"red=dark green=dark\"*) echo RESULT oneslot_night_filter=O\"\"K;; esac\r" \
        --send "+24:mkdir -p /data/codex && echo 1 > /data/codex/night_mode.conf && echo RESULT oneslot_boot1_done=O\"\"K\r" \
        --pmemsave "$FLASH_ADDR:0x1000000:$boot1_after" -- \
        "${loader_qemu[@]}" -serial null -serial stdio \
        -device loader,file="$staged",addr=$FLASH_ADDR,force-raw=on -append "$kargs"
    grep -aF "k6-loader: verified active stage-2 $stage2_id" "$R/oneslot-boot1.log"
    grep -aF 'Will call new kernel' "$R/oneslot-boot1.log"
    grep -aF 'handing over to stock /sbin/init' "$R/oneslot-boot1.log"
    guest_result oneslot_night_filter "$R/oneslot-boot1.log"
    guest_result oneslot_boot1_done "$R/oneslot-boot1.log"

    # 3. Boot 2 via one-slot Malta kexec trampoline -> verify rw + night_mode persisted and mtd2 untouched.
    python3 "$HERE/qemu_run.py" --log "$R/oneslot-boot2.log" --seconds "$secs" \
        --expect "handing over to stock /sbin/init" --finish-on "RESULT oneslot_boot2_done=OK" \
        --send '+18:\r' \
        --send "+20:test \"\$(cat /etc/k6-oneslot-rw)\" = k6-oneslot-rw && $find_p; [ \"\$(cat \$P/night_mode)\" = 1 ] && echo 4 > \$P/led && [ \"\$(cat \$P/led_shown)\" = 0 ] && echo 1 > \$P/led && [ \"\$(cat \$P/led_shown)\" = 1 ] && echo RESULT oneslot_boot2_done=O\"\"K\r" \
        --pmemsave "$FLASH_ADDR:0x1000000:$boot2_after" -- \
        "${loader_qemu[@]}" -serial null -serial stdio \
        -device loader,file="$boot1_after",addr=$FLASH_ADDR,force-raw=on -append "$kargs"
    grep -aF "k6-loader: verified active stage-2 $stage2_id" "$R/oneslot-boot2.log"
    grep -aF 'night mode on (the front light shows errors and pairing only)' "$R/oneslot-boot2.log"
    guest_result oneslot_boot2_done "$R/oneslot-boot2.log"
    printf '\n' >> "$R/oneslot-boot2.log"
    python3 - "$base" "$staged" "$boot2_after" <<'PY' | tee -a "$R/oneslot-boot2.log"
import sys
base, staged, after = [open(p, 'rb').read() for p in sys.argv[1:4]]
# mtd2 (stock 2.6.31 fallback) must stay byte-identical to stock backup end-to-end.
assert base[0x100000:0x1f0000] == after[0x100000:0x1f0000], 'mtd2 changed!'
parts = [(0x0, 0x10000), (0x10000, 0xf0000), (0x100000, 0xf0000), (0x1f0000, 0x400000),
         (0x5f0000, 0x500000), (0xaf0000, 0x500000), (0xff0000, 0x10000)]
changed = [i for i, (o, s) in enumerate(parts) if staged[o:o + s] != after[o:o + s]]
assert changed == [4], f'unexpected runtime partition changes: {changed}'
print('RESULT oneslot_mtd2_stock_identical=OK')
print('RESULT oneslot_only_data_changed=OK')
PY

    # 4. Missing stage-2 on mtd5: safe fault halt, zero PID 1 panic across > PANIC_TIMEOUT (5 s).
    python3 "$HERE/qemu_run.py" --log "$R/oneslot-missing.log" --seconds 15 \
        --expect "entering safe fault halt" -- \
        "${loader_qemu[@]}" -serial null -serial stdio \
        -device loader,file="$base",addr=$FLASH_ADDR,force-raw=on -append "$kargs"
    grep -aF 'ERROR: no stage-2 boot pointer (/kernel6/boot/active) on mtd5' "$R/oneslot-missing.log"
    grep -aF 'entering safe fault halt (PID 1 will not panic' "$R/oneslot-missing.log"
    ! grep -aq 'Kernel panic' "$R/oneslot-missing.log"
    echo 'RESULT oneslot_missing_no_panic=OK'

    # 5. Corrupt stage-2 on mtd5 (no previous): SHA-256 mismatch -> safe fault halt, zero PID 1 panic.
    # 6. Corrupt active + valid previous: active rejected -> falls back cleanly to previous and boots!
    local mut_dir="$T/oneslot-mut" mut_cpio="$T/oneslot-mut.cpio"
    for mode in corrupt fallback; do
        initramfs "$mut_dir" "$HERE/cache_fixture.sh" "$mut_cpio" \
            sh mount umount mkdir rm cp cat printf sync sleep
        cat > "$mut_dir/init" <<INIT
#!/bin/sh
set -eu
export PATH=/bin
mount -t proc proc /proc
mount -t devtmpfs dev /dev
mount -t jffs2 /dev/mtdblock5 /mnt/cache
boot=/mnt/cache/kernel6/boot
id=\$(cat "\$boot/active")
if [ "$mode" = corrupt ]; then
    printf '%0128d\n' 0 > "\$boot/\$id/kernel.uImage"
    rm -f "\$boot/previous"
else
    # Keep valid stage-2 in previous; activate a corrupt bundle (>= 64 B) whose manifest
    # is valid but whose kernel.uImage fails SHA-256 verification.
    printf '%s\n' "\$id" > "\$boot/previous"
    bad_dir="\$boot/0000000000000000000000000000000000000000000000000000000000000000"
    mkdir -p "\$bad_dir"
    printf '%0128d\n' 1 > "\$bad_dir/kernel.uImage"
    printf 'ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff  kernel.uImage\n' > "\$bad_dir/SHA256SUMS"
    bad_id=\$(/bin/busybox sha256sum "\$bad_dir/SHA256SUMS" | /bin/busybox awk '{print \$1}')
    /bin/busybox mv "\$bad_dir" "\$boot/\$bad_id"
    printf '%s\n' "\$bad_id" > "\$boot/active"
fi
sync
umount /mnt/cache
echo "RESULT oneslot_mut_$mode=OK"
while :; do sleep 60; done
INIT
        chmod 755 "$mut_dir/init"
        (cd "$mut_dir" && find . | cpio -o -H newc --quiet) > "$mut_cpio"
        local out_bin="$corrupt"
        [ "$mode" = fallback ] && out_bin="$fallback"
        rm -f "$out_bin"
        python3 "$HERE/qemu_run.py" --log "$R/oneslot-mut-$mode.log" --seconds 30 \
            --finish-on "RESULT oneslot_mut_$mode=OK" --pmemsave "$FLASH_ADDR:0x1000000:$out_bin" -- \
            "${QEMU[@]}" -serial null -serial stdio -initrd "$mut_cpio" \
            -device loader,file="$staged",addr=$FLASH_ADDR,force-raw=on -append "$MEMORY $MTD_BOTH_RW"
    done

    python3 "$HERE/qemu_run.py" --log "$R/oneslot-corrupt.log" --seconds 15 \
        --expect "entering safe fault halt" -- \
        "${loader_qemu[@]}" -serial null -serial stdio \
        -device loader,file="$corrupt",addr=$FLASH_ADDR,force-raw=on -append "$kargs"
    grep -aF 'stage-2 kernel.uImage SHA-256 mismatch' "$R/oneslot-corrupt.log"
    grep -aF 'entering safe fault halt (PID 1 will not panic' "$R/oneslot-corrupt.log"
    ! grep -aq 'Kernel panic' "$R/oneslot-corrupt.log"
    echo 'RESULT oneslot_corrupt_no_panic=OK'

    python3 "$HERE/qemu_run.py" --log "$R/oneslot-fallback.log" --seconds "$secs" \
        --expect "handing over to stock /sbin/init" --finish-on "RESULT oneslot_fallback_boot=OK" \
        --send '+18:\r' --send '+20:echo RESULT oneslot_fallback_boot=O""K\r' -- \
        "${loader_qemu[@]}" -serial null -serial stdio \
        -device loader,file="$fallback",addr=$FLASH_ADDR,force-raw=on -append "$kargs"
    grep -aF 'stage-2 kernel.uImage SHA-256 mismatch' "$R/oneslot-fallback.log"
    grep -aF 'active stage-2 unavailable; trying previous fallback' "$R/oneslot-fallback.log"
    grep -aF "verified previous stage-2 $stage2_id" "$R/oneslot-fallback.log"
    guest_result oneslot_fallback_boot "$R/oneslot-fallback.log"
    echo 'RESULT oneslot_all=OK'
}

test_stage_recovery() {
    local stager="$OUT_DIR/k6-stage-recovery" uimage="$OUT_DIR/harmony-hub-recovery.uImage"
    local base="$T/stage-recovery-base.bin" after="$T/stage-recovery-after.bin"
    local dir="$T/stage-recovery" cpio="$T/stage-recovery.cpio" log="$R/stage-recovery.log"
    local result

    [ -x "$stager" ] || { echo "Run build.sh stage-recovery first" >&2; return 1; }
    [ -s "$uimage" ] || { echo "Run build.sh recovery first" >&2; return 1; }
    flash_image "$base"
    initramfs "$dir" "$HERE/cache_fixture.sh" "$cpio" \
        sh mount umount mkdir cp cat dd df grep sha256sum chroot sleep
    mkdir -p "$dir/jail" "$dir/fixture"
    cp "$stager" "$dir/fixture/"
    # good: the real recovery image. second: another valid one. badcrc: its manifest matches but
    # its data CRC does not. toobig: valid, but larger than what is left on mtd5.
    python3 - "$uimage" "$dir/fixture" <<'PY'
import hashlib, os, random, struct, sys, zlib
def uimage(size):
    data = random.Random(size).randbytes(size)
    def header(crc):
        return struct.pack('>7I4B32s', 0x27051956, crc, 0, size, 0x80060000, 0x80060000,
                           zlib.crc32(data), 5, 5, 2, 3, b'Linux-test-recovery')
    return header(zlib.crc32(header(0))) + data
second = uimage(300000)
for name, image in (('good', open(sys.argv[1], 'rb').read()), ('second', second),
                    ('badcrc', second[:-1] + bytes([second[-1] ^ 1])), ('toobig', uimage(4600000))):
    manifest = f'{hashlib.sha256(image).hexdigest()}  kernel.uImage\n'.encode()
    bundle = os.path.join(sys.argv[2], name, hashlib.sha256(manifest).hexdigest())
    os.makedirs(bundle)
    open(os.path.join(bundle, 'kernel.uImage'), 'wb').write(image)
    open(os.path.join(bundle, 'SHA256SUMS'), 'wb').write(manifest)
PY
    cat > "$dir/init" <<'INIT'
#!/bin/sh
set -eu
export PATH=/bin
mount -t proc proc /proc
mount -t devtmpfs dev /dev
cache=/mnt/cache boot=/mnt/cache/kernel6/boot

# The stager's root holds the stager and the bundles: no shell and no BusyBox.
mount -t tmpfs tmpfs /jail
cp -r /fixture/* /jail/
mkdir /jail/proc /jail/sys /jail/dev /jail/tmp
mount -t proc proc /jail/proc
mount -t sysfs sysfs /jail/sys
mount -t devtmpfs dev /jail/dev
stage() { chroot /jail /k6-stage-recovery "$@"; }
bundle() { set -- /jail/$1/*; echo "${1#/jail}"; }
die() { echo "ERROR: $*"; exit 1; }
refused() {  # $1 expected reason, then the stager's arguments
    why=$1; shift
    if out=$(stage "$@" 2>&1); then die "accepted $*"; fi
    echo "$out"
    case "$out" in *"$why"*) ;; *) die "expected: $why" ;; esac
}
no_leaks() {
    if grep -q k6-recovery /proc/mounts; then die "the private mount leaked"; fi
    set -- /jail/tmp/*
    [ ! -e "$1" ] || die "left $1 behind"
}
verify() {  # $1 bundle: read everything back through a new mount
    id=${1##*/}
    mount -t jffs2 -o ro /dev/mtdblock5 $cache
    [ "$(cat $boot/active)" = "$id" ] || die "active is not $id"
    set -- $(sha256sum $boot/$id/SHA256SUMS)
    [ "$1" = "$id" ] || die "SHA256SUMS does not hash to $id"
    (cd $boot/$id && sha256sum -c SHA256SUMS) || die "kernel.uImage differs"
    [ ! -e $boot/previous ] || die "a previous pointer appeared"
    [ ! -e $boot/active.new ] || die "active.new was left behind"
    umount $cache
}
good=$(bundle good) second=$(bundle second) badcrc=$(bundle badcrc) toobig=$(bundle toobig)

# Two-slot 6.18: nothing else has mtd5 mounted.
stage "$good"
no_leaks
if grep -q mtdblock5 /proc/mounts; then die "mtd5 is still mounted"; fi
verify "$good"
echo "RESULT stage_recovery_fresh=OK"

# Stock: /cache is mounted read-write the whole time.
mount -t jffs2 /dev/mtdblock5 $cache
df -k $cache
stage "$good"
refused "bad data CRC" --replace-active "$badcrc"
refused "pass --replace-active" "$second"
refused "No space left on device" --replace-active "$toobig"
[ ! -e $boot/${toobig##*/} ] || die "the failed copy still fills mtd5"
df -k $cache
no_leaks
umount $cache
verify "$good"
echo "RESULT stage_recovery_failures_keep_active=OK"

# A copy cut short by a power loss is redone; the replaced bundle stays.
mount -t jffs2 /dev/mtdblock5 $cache
mkdir $boot/${second##*/}
dd if=/jail$second/kernel.uImage of=$boot/${second##*/}/kernel.uImage bs=4096 count=20
stage --replace-active "$second"
no_leaks
umount $cache
verify "$second"
stage --replace-active "$good"
verify "$good"
echo "RESULT stage_recovery_restage_and_replace=OK"
echo "RESULT stage_recovery_done=OK"
while :; do sleep 60; done
INIT
    chmod 755 "$dir/init"
    (cd "$dir" && find . | cpio -o -H newc --quiet) > "$cpio"
    rm -f "$after"
    python3 "$HERE/qemu_run.py" --log "$log" --seconds 180 \
        --finish-on "RESULT stage_recovery_done=OK" --pmemsave "$FLASH_ADDR:0x1000000:$after" -- \
        "${QEMU[@]}" -serial null -serial stdio -initrd "$cpio" \
        -device loader,file="$base",addr=$FLASH_ADDR,force-raw=on -append "$MEMORY $MTD_BOTH_RW"
    for result in fresh failures_keep_active restage_and_replace; do
        guest_result "stage_recovery_$result" "$log"
    done
    python3 - "$base" "$after" <<'PY'
import sys
a, b = (open(p, 'rb').read() for p in sys.argv[1:3])
assert a[:0xaf0000] == b[:0xaf0000] and a[0xff0000:] == b[0xff0000:], 'more than mtd5 changed'
assert a != b, 'mtd5 did not change'
print('RESULT stage_recovery_only_mtd5_changed=OK')
PY
}

# Factory reset (Pair held at power-on): /init must erase mtd4 ONLY. Since #409 the stage-2
# 6.18 kernel, the module sets and the boot pointers live on mtd5, so erasing mtd5 as Sprint 2
# did left the one-slot loader with no stage-2: fault_halt (solid red LED), mtd1 still valid,
# so U-Boot never fell back to mtd2, and the hub needed serial. Boot 1 runs the reset; boot 2
# is an ordinary reboot that must come up in a fresh 6.18 install.
test_factoryreset() {
    local loader="$OUT_DIR/vmlinux-malta-loader" stage2_tar="$OUT_DIR/qemu-stage2.tar"
    local base="$T/fr-base.bin" staged="$T/fr-staged.bin"
    local after1="$T/fr-boot1.after" stage2_id dir cpio
    local loader_qemu=("${QEMU[@]}")
    local kargs="mem=64M console=ttyS1 $MTD_DATA_RW rdinit=/init"
    local kargs_reset="$kargs factoryreset"
    local secs="${BOOT_SECONDS:-110}"
    # The marker is planted at the top level of mtd4, so after migration it would show up as
    # /k6-factory-reset-marker, /data/... or /data/upper/... in the running system.
    local gone='test ! -e /k6-factory-reset-marker && test ! -e /data/k6-factory-reset-marker && test ! -e /data/upper/k6-factory-reset-marker'

    # Loud prerequisites, never a skip dressed as success (the #437 pattern).
    [ -s "$KERNEL" ] || { echo "factoryreset: $KERNEL missing (run build.sh malta first)" >&2; return 1; }
    [ -s "$BUSYBOX" ] || { echo "factoryreset: $BUSYBOX missing (run build.sh busybox first)" >&2; return 1; }
    [ -s "$loader" ] || { echo "factoryreset: $loader missing (run build.sh malta-loader first)" >&2; return 1; }
    [ -s "$stage2_tar" ] || { echo "factoryreset: $stage2_tar missing (run build.sh malta first)" >&2; return 1; }
    [ -s "$OUT_DIR/qemu-modules.tar" ] || { echo "factoryreset: $OUT_DIR/qemu-modules.tar missing (run build.sh malta first)" >&2; return 1; }
    [ -s "$OUT_DIR/k6-stage" ] || { echo "factoryreset: $OUT_DIR/k6-stage missing (run build.sh hub first)" >&2; return 1; }
    stage2_id=$(cat "$OUT_DIR/qemu-stage2-id")
    loader_qemu[${#loader_qemu[@]}-1]="$loader"
    flash_image "$base"

    # 1. A normal one-slot hub: module set + stage-2 on mtd5, and a marker on mtd4.
    dir="$T/fr-prep" cpio="$T/fr-prep.cpio"
    initramfs "$dir" "$HERE/factoryreset_fixture.sh" "$cpio" \
        sh mount umount mkdir rm cp cat grep awk df sync sleep ln realpath mktemp flock rmdir mv printf
    mkdir -p "$dir/fixture/sets" "$dir/fixture/stage2"
    cp "$OUT_DIR/k6-stage" "$HERE/../tools/stage-module-set.sh" "$HERE/../tools/stage-stage2.sh" "$dir/fixture/"
    tar -C "$dir/fixture/sets" -xf "$OUT_DIR/qemu-modules.tar"
    tar -C "$dir/fixture/stage2" -xf "$stage2_tar"
    (cd "$dir" && find . | cpio -o -H newc --quiet) > "$cpio"
    rm -f "$staged"
    python3 "$HERE/qemu_run.py" --log "$R/fr-prep.log" --seconds 120 \
        --finish-on "RESULT factoryreset_fixture=OK" --pmemsave "$FLASH_ADDR:0x1000000:$staged" -- \
        "${QEMU[@]}" -serial null -serial stdio -initrd "$cpio" \
        -device loader,file="$base",addr=$FLASH_ADDR,force-raw=on -append "$MEMORY $MTD_BOTH_RW"
    guest_result factoryreset_fixture "$R/fr-prep.log"

    # 2. Boot 1: the reset itself. It must erase the data partition and still hand over to
    #    stock init; before the fix it erased mtd5 too and stopped in recovery.
    rm -f "$after1"
    python3 "$HERE/qemu_run.py" --log "$R/fr-boot1.log" --seconds "$secs" \
        --expect "handing over to stock /sbin/init" --finish-on "RESULT fr_boot1_done=OK" \
        --send '+18:\r' \
        --send "+22:$gone && echo RESULT fr_data_erased=O\"\"K\r" \
        --send "+26:echo RESULT fr_boot1_done=O\"\"K\r" \
        --pmemsave "$FLASH_ADDR:0x1000000:$after1" -- \
        "${loader_qemu[@]}" -serial null -serial stdio \
        -device loader,file="$staged",addr=$FLASH_ADDR,force-raw=on -append "$kargs_reset"
    grep -aF 'factory reset requested at boot: erasing data (mtd4) only' "$R/fr-boot1.log"
    grep -aF 'factory reset done; booting into a fresh 6.18 install' "$R/fr-boot1.log"
    grep -aF "k6-loader: verified active stage-2 $stage2_id" "$R/fr-boot1.log"
    guest_result fr_data_erased "$R/fr-boot1.log"
    guest_result fr_boot1_done "$R/fr-boot1.log"
    # mtd5 (the store) must be byte-identical to the staged image: only mtd4 may change.
    python3 - "$staged" "$after1" <<'PY' | tee -a "$R/fr-boot1.log"
import sys
a, b = open(sys.argv[1], 'rb').read(), open(sys.argv[2], 'rb').read()
parts = [(0x0, 0x10000), (0x10000, 0xf0000), (0x100000, 0xf0000), (0x1f0000, 0x400000),
         (0x5f0000, 0x500000), (0xaf0000, 0x500000), (0xff0000, 0x10000)]
changed = [i for i, (o, s) in enumerate(parts) if a[o:o + s] != b[o:o + s]]
print(f"RESULT fr_changed_partitions={','.join(f'mtd{i}' for i in changed) or 'none'}")
print(f"RESULT fr_only_data_changed={'OK' if changed == [4] else 'NO ' + str(changed)}")
PY
    grep -aq '^RESULT fr_only_data_changed=OK' "$R/fr-boot1.log"

    # 3. Boot 2: an ordinary reboot. The loader must still verify stage-2 from mtd5 and the
    #    hub must boot 6.18 on the fresh data partition (before the fix: safe fault halt).
    python3 "$HERE/qemu_run.py" --log "$R/fr-boot2.log" --seconds "$secs" \
        --expect "handing over to stock /sbin/init" --finish-on "RESULT fr_boot2_done=OK" \
        --send '+18:\r' \
        --send "+22:$gone && echo RESULT fr_still_fresh=O\"\"K\r" \
        --send "+26:echo RESULT fr_boot2_done=O\"\"K\r" -- \
        "${loader_qemu[@]}" -serial null -serial stdio \
        -device loader,file="$after1",addr=$FLASH_ADDR,force-raw=on -append "$kargs"
    grep -aF "k6-loader: verified active stage-2 $stage2_id" "$R/fr-boot2.log"
    ! grep -aq 'entering safe fault halt' "$R/fr-boot2.log"
    ! grep -aq 'Kernel panic' "$R/fr-boot1.log" "$R/fr-boot2.log"
    guest_result fr_still_fresh "$R/fr-boot2.log"
    guest_result fr_boot2_done "$R/fr-boot2.log"
    echo 'RESULT factoryreset_all=OK'
}

# pack_prep MODE IN OUT NAME [hub]: run the real staging tools in a disposable guest and save
# the flash. Used by pack and budget; see qemu/pack_fixture.sh for the modes. "hub" stages the
# real Hub artifacts (k6s2-stage2.tar + k6s2-core.sqfs + k6s2-dongle.sqfs) instead of the
# Malta test ones, which is what the budget measurement needs.
pack_prep() {
    local mode="$1" in="$2" out="$3" name="$4" set="${5:-qemu}"
    local dir="$T/$name" cpio="$T/$name.cpio"
    [ -s "$KERNEL" ] || { echo "pack: $KERNEL missing (run build.sh malta first)" >&2; return 1; }
    [ -s "$BUSYBOX" ] || { echo "pack: $BUSYBOX missing (run build.sh busybox first)" >&2; return 1; }
    [ -s "$OUT_DIR/k6-stage" ] || { echo "pack: $OUT_DIR/k6-stage missing (run build.sh hub first)" >&2; return 1; }
    initramfs "$dir" "$HERE/pack_fixture.sh" "$cpio" \
        sh mount umount mkdir rm cp cat grep awk df sync sleep ln realpath mktemp flock rmdir mv wc sed printf dd sha256sum
    mkdir -p "$dir/fixture/sets" "$dir/fixture/stage2" "$dir/fixture/packs"
    printf '%s\n' "$mode" > "$dir/fixture/mode"
    cp "$OUT_DIR/k6-stage" "$HERE/../tools/stage-module-set.sh" "$HERE/../tools/stage-stage2.sh" \
       "$HERE/../tools/stage-pack.sh" "$dir/fixture/"
    if [ "$set" = hub ]; then
        cp "$OUT_DIR/k6s2-core.sqfs" "$dir/fixture/packs/core.sqfs"
        cp "$OUT_DIR/k6s2-dongle.sqfs" "$dir/fixture/packs/dongle.sqfs"
        cp "$OUT_DIR/k6s2-core-pack-id" "$dir/fixture/expected-pack-id"
        cp "$OUT_DIR/k6s2-dongle-pack-id" "$dir/fixture/expected-dongle-pack-id"
        tar -C "$dir/fixture/stage2" -xf "$OUT_DIR/k6s2-stage2.tar"
    else
        cp "$OUT_DIR/qemu-core-pack-id" "$dir/fixture/expected-pack-id"
        cp "$OUT_DIR/qemu-core.sqfs" "$dir/fixture/packs/core.sqfs"
        [ -f "$T/qemu-core-foreign.sqfs" ] && cp "$T/qemu-core-foreign.sqfs" "$dir/fixture/packs/foreign.sqfs"
        tar -C "$dir/fixture/sets" -xf "$OUT_DIR/qemu-modules.tar"
        tar -C "$dir/fixture/stage2" -xf "$OUT_DIR/qemu-stage2.tar"
    fi
    (cd "$dir" && find . | cpio -o -H newc --quiet) > "$cpio"
    rm -f "$out"
    python3 "$HERE/qemu_run.py" --log "$R/$name.log" --seconds 120 \
        --finish-on "RESULT pack_fixture=OK" --pmemsave "$FLASH_ADDR:0x1000000:$out" -- \
        "${QEMU[@]}" -serial null -serial stdio -initrd "$cpio" \
        -device loader,file="$in",addr=$FLASH_ADDR,force-raw=on -append "$MEMORY $MTD_BOTH_RW"
    guest_result pack_fixture "$R/$name.log"
}

# Read-only SquashFS-xz core pack on mtd5: a good pack boots from the verified pack by loop;
# a corrupt, missing or wrong-ID pack is never mounted, never loaded, and never stops boot
# (the hub falls back to the embedded recovery set with PID 1 alive). The wrong-ID case is
# also the state an interrupted store update leaves behind: the old stage-2 boots and finds
# a pack whose ID it does not recognise.
test_pack() {
    local loader="$OUT_DIR/vmlinux-malta-loader" stage2_tar="$OUT_DIR/qemu-stage2.tar"
    local base="$T/pack-base.bin" stage2_id id pack_id modules mode flash log
    local loader_qemu=("${QEMU[@]}")
    local kargs="mem=64M console=ttyS1 $MTD_DATA_RW rdinit=/init"
    local secs="${BOOT_SECONDS:-110}"

    [ -s "$KERNEL" ] || { echo "pack: $KERNEL missing (run build.sh malta first)" >&2; return 1; }
    [ -s "$BUSYBOX" ] || { echo "pack: $BUSYBOX missing (run build.sh busybox first)" >&2; return 1; }
    [ -s "$loader" ] || { echo "pack: $loader missing (run build.sh malta-loader first)" >&2; return 1; }
    [ -s "$stage2_tar" ] || { echo "pack: $stage2_tar missing (run build.sh malta first)" >&2; return 1; }
    [ -s "$OUT_DIR/qemu-core.sqfs" ] || { echo "pack: $OUT_DIR/qemu-core.sqfs missing (run build.sh malta first)" >&2; return 1; }
    [ -s "$OUT_DIR/qemu-core-pack-id" ] || { echo "pack: $OUT_DIR/qemu-core-pack-id missing (run build.sh malta first)" >&2; return 1; }
    command -v mksquashfs > /dev/null || { echo "pack: mksquashfs missing (run via docker.sh)" >&2; return 1; }
    stage2_id=$(cat "$OUT_DIR/qemu-stage2-id")
    id=$(cat "$OUT_DIR/qemu-module-id")
    pack_id=$(cat "$OUT_DIR/qemu-core-pack-id")
    modules=$(tar -xOf "$OUT_DIR/qemu-modules.tar" "$id/load.list" | wc -l)
    loader_qemu[${#loader_qemu[@]}-1]="$loader"
    flash_image "$base"

    # A second, internally valid pack: the same modules with one file changed, so its ID
    # differs from this build's.
    rm -rf "$T/foreign" && mkdir -p "$T/foreign"
    tar -xf "$OUT_DIR/qemu-modules.tar" -C "$T/foreign"
    printf 'another build\n' >> "$T/foreign/$id/wpa_supplicant"
    mksquashfs "$T/foreign/$id" "$T/qemu-core-foreign.sqfs" -b 128K -comp xz -noappend \
        -all-root -no-xattrs -no-exports -processors 1 > "$T/foreign-mksquashfs.log" 2>&1 ||
        { tail -n 10 "$T/foreign-mksquashfs.log" >&2; return 1; }
    test "$(sha256sum "$T/qemu-core-foreign.sqfs" | cut -d ' ' -f1)" != "$pack_id"

    # Good pack: the store holds the pack and the stage-2 kernel, and no extracted set.
    pack_prep pack-good "$base" "$T/pack-good.bin" pack-good
    python3 "$HERE/qemu_run.py" --log "$R/pack-good.log" --seconds "$secs" \
        --expect "handing over to stock /sbin/init" --finish-on "RESULT pack_good_done=OK" \
        --send '+18:\r' \
        --send "+22:test -d /sys/module/cfg80211 && test -d /sys/module/mac80211 && ! grep -q 'mtdblock5 ' /proc/mounts && ! grep -q 'loop' /proc/mounts && test -f /ram/codex-core-pack-id && echo RESULT pack_good_loaded=O\"\"K\r" \
        --send "+26:echo RESULT pack_good_done=O\"\"K\r" -- \
        "${loader_qemu[@]}" -serial null -serial stdio \
        -device loader,file="$T/pack-good.bin",addr=$FLASH_ADDR,force-raw=on -append "$kargs"
    grep -aF "core pack $pack_id verified by SHA-256 and mounted read-only" "$R/pack-good.log"
    grep -aF "module store $id verified on mtd5 ($modules modules)" "$R/pack-good.log"
    guest_result pack_good_loaded "$R/pack-good.log"
    guest_result pack_good_done "$R/pack-good.log"

    # Corrupt, missing and wrong-ID packs: nothing may be mounted or loaded from them, and
    # the hub must fall back to the embedded recovery set instead of failing to boot.
    for mode in corrupt missing wrongid; do
        flash="$T/pack-$mode.bin"
        pack_prep "pack-$mode" "$base" "$flash" "pack-$mode"
        log="$R/pack-$mode.log"
        python3 "$HERE/qemu_run.py" --log "$log" --seconds "$secs" \
            --expect "recovery root ready" --send '+1:\r' -- \
            "${loader_qemu[@]}" -serial null -serial stdio \
            -device loader,file="$flash",addr=$FLASH_ADDR,force-raw=on -append "$kargs"
        grep -aF "no core pack with this build's ID on mtd5" "$log"
        grep -aF 'using embedded Wi-Fi recovery' "$log"
        grep -aF 'recovery: no WPA2 supplicant available (mtd5 has no staged set)' "$log"
        ! grep -aq 'verified by SHA-256 and mounted read-only' "$log"
        ! grep -aq 'handing over to stock\|Kernel panic' "$log"
        echo "RESULT pack_${mode}_refused=OK"
    done
    echo 'RESULT pack_all=OK'
}

# Measured flash budgets (REVIEW_FLASH_STORAGE_LAYOUT.md §3C): mtd5 with stage-2 + core.sqfs +
# dongle.sqfs together, and a full Hub 1 configuration on mtd4 with the dongle pack staged
# there. HUB1_BACKUP must hold that hub's mtd0.bin..mtd6.bin.
test_budget() {
    local base="$T/budget-base.bin" hub1="$T/budget-hub1.bin"
    [ -s "$OUT_DIR/k6s2-core.sqfs" ] || { echo "budget: $OUT_DIR/k6s2-core.sqfs missing (run build.sh hub first)" >&2; return 1; }
    [ -s "$OUT_DIR/k6s2-dongle.sqfs" ] || { echo "budget: $OUT_DIR/k6s2-dongle.sqfs missing (run build.sh hub first)" >&2; return 1; }
    [ -s "$OUT_DIR/k6s2-stage2.tar" ] || { echo "budget: $OUT_DIR/k6s2-stage2.tar missing (run build.sh hub first)" >&2; return 1; }
    [ -n "${HUB1_BACKUP:-}" ] && [ -f "$HUB1_BACKUP/mtd4.bin" ] ||
        { echo "budget: set HUB1_BACKUP to a full Hub 1 flash backup (mtd0.bin..mtd6.bin)" >&2; return 1; }
    flash_image "$base"
    cat "$HUB1_BACKUP"/mtd{0,1,2,3,4,5,6}.bin > "$hub1"
    [ "$(stat -c %s "$hub1")" = 16777216 ] || { echo "Error: Hub 1 flash image is not 16 MB" >&2; return 1; }

    pack_prep budget "$base" "$T/budget-mtd5.bin" budget-mtd5 hub
    grep -aE '^RESULT (mtd5_|dongle_on_cache)' "$R/budget-mtd5.log"
    grep -aq '^RESULT mtd5_with_dongle_avail_kib=[0-9]' "$R/budget-mtd5.log" || return 1

    pack_prep hub1 "$hub1" "$T/budget-hub1-out.bin" budget-hub1 hub
    grep -aE '^RESULT hub1_mtd4_(used|avail)_kib=' "$R/budget-hub1.log"

    pack_prep hub1-dongle "$hub1" "$T/budget-hub1-dongle-out.bin" budget-hub1-dongle hub
    grep -aE '^RESULT hub1_(dongle_on_mtd4|mtd4_avail_after_dongle_kib)=' "$R/budget-hub1-dongle.log"
    echo 'RESULT budget_all=OK'
}

test_hal() {  # stock hal with/without the libcrashlog preload, top-down vs legacy mmap layout    initramfs "$T/initramfs-hal" "$HERE/hal_test_init.sh" "$T/hal-initrd.cpio" \
        sh mount umount ls cat grep wc head tail dmesg uname sleep kill chroot mkdir pidof poweroff
    flash_image "$T/flash-hal.bin"
    timeout 600 "${QEMU[@]}" -serial stdio -initrd "$T/hal-initrd.cpio" \
        -device loader,file="$T/flash-hal.bin",addr=$FLASH_ADDR,force-raw=on \
        -append "$KARGS rdinit=/init" < /dev/null | tee "$R/hal-test.log"
    grep -a '^RESULT' "$R/hal-test.log"
}

test_ble() {
    # MIPS test binaries: prebuilt on the host (zig) into $OUT_DIR, because
    # the docker image has no zig and the hub repo is not mounted there.
    # Host side: zig cc -target mips-linux-musleabi -o out/vhci_peer
    #   tools/codex-ble-test/vhci_peer.c
    # codex_ble is staged into $OUT_DIR on the host by docker.sh (the same
    # pattern as wifi5g's product scripts); the repo copy is the fallback
    # for a host run. Neither present is a loud failure, never a skip.
    local repo_root
    repo_root="$(cd "$HERE/../../.." && pwd)"
    [ -s "$KERNEL" ] || { echo "ble: $KERNEL missing (run build.sh malta first)" >&2; return 1; }
    [ -s "$BUSYBOX" ] || { echo "ble: $BUSYBOX missing (run build.sh busybox first)" >&2; return 1; }
    [ -f "$OUT_DIR/vhci_peer" ] || { echo "ble: $OUT_DIR/vhci_peer missing (cross-build tools/codex-ble-test/vhci_peer.c first)" >&2; return 1; }
    [ -f "$OUT_DIR/qemu-ble-modules.tar" ] || { echo "ble: $OUT_DIR/qemu-ble-modules.tar missing (run build.sh malta first)" >&2; return 1; }
    local ble_bin="$OUT_DIR/codex_ble"
    [ -f "$ble_bin" ] || ble_bin="$repo_root/payload/bin/codex_ble"
    [ -f "$ble_bin" ] || { echo "ble: codex_ble missing (staged $OUT_DIR/codex_ble and repo $repo_root/payload/bin/codex_ble both absent; run via docker.sh, which stages it into out/ on the host, or run tools/repin.sh codex_ble)" >&2; return 1; }
    local stage="$T/ble-stage" moddir
    moddir="$T/ble-modules"
    rm -rf "$stage" "$moddir" && mkdir -p "$moddir"
    tar -xf "$OUT_DIR/qemu-ble-modules.tar" -C "$moddir"
    initramfs "$stage" "$HERE/ble_test_init.sh" "$T/ble-initrd.cpio" \
        sh mount umount mkdir insmod mknod cat grep sleep wget stat kill sync poweroff chmod ifconfig ip
    mkdir -p "$stage/fixture"
    cp "$moddir"/*.ko "$moddir/load.list" "$stage/fixture/"
    cp "$OUT_DIR/vhci_peer" "$stage/fixture/vhci_peer"
    cp "$ble_bin" "$stage/fixture/codex_ble"
    chmod 755 "$stage/fixture/vhci_peer" "$stage/fixture/codex_ble"
    (cd "$stage" && find . | cpio -o -H newc --quiet) > "$T/ble-initrd.cpio"
    timeout 300 "${QEMU[@]}" -serial stdio -initrd "$T/ble-initrd.cpio" \
        -append "mem=128M@0 mem=112M@144M console=ttyS0 rdinit=/init" < /dev/null | tee "$R/ble-test.log"
    grep -a '^RESULT' "$R/ble-test.log"
    guest_result ble_done "$R/ble-test.log"
}

# Layout R full-image end-to-end offline proof (REVIEW_FLASH_STORAGE_LAYOUT.md, D6-D8):
#   mtd0 u-boot   0x000000  64 KiB ro
#   mtd1 loader   0x010000 960 KiB rw  (6.18 kexec trampoline + 2s button window + mtd2 fallback)
#   mtd2 recovery 0x100000 1728 KiB rw (6.18 USB CDC-NCM WINNCM + DHCP + httpd API + key-only SSH)
#   mtd3 root     0x2b0000 3136 KiB rw/ro (slim root + complete BusyBox 1.37, squashfs-xz -b 256K)
#   mtd4 data     0x5c0000 5696 KiB rw (JFFS2 persistent overlay upper + Melodious)
#   mtd5 store    0xb50000 4736 KiB rw (JFFS2 stage-2 norescue + core.sqfs + dongle.sqfs, 448 KiB floor, D18)
#   mtd6 mfg      0xff0000  64 KiB ro
test_layout_r() {
    local norescue_elf="$OUT_DIR/vmlinux-malta-norescue"
    local loader="$OUT_DIR/vmlinux-malta-loader"
    local loader_uimg="$OUT_DIR/vmlinux-malta-loader.uImage"
    local rec_elf="$OUT_DIR/vmlinux-malta-recovery"
    local rec_uimg="$OUT_DIR/vmlinux-malta-recovery.uImage"
    local stage2_uimg="$OUT_DIR/vmlinux-malta.uImage"
    local stage2_tar="$OUT_DIR/qemu-stage2.tar"
    local slim_root="$OUT_DIR/slim-root-extra.sqfs"
    local stock_tar="$R/stock-fs.tar"
    local hub_loader="$OUT_DIR/harmony-hub-loader-layout-r.uImage"
    local hub_rec="$OUT_DIR/harmony-hub-recovery.uImage"
    local hub_stage2_tar="$OUT_DIR/k6s2-layout-r-stage2.tar"
    local hub_core="$OUT_DIR/k6s2-core.sqfs"
    local hub_dongle="$OUT_DIR/k6s2-dongle.sqfs"
    local secs="${BOOT_SECONDS:-130}"
    local stage2_id core_pack_id
    local MTD_LR="phram.phram=nor,$FLASH_ADDR,16Mi,64ki mtdparts=nor:64k(u-boot)ro,960k(loader),1728k(recovery),3136k(root),5696k(data),4736k(store),64k(mfg)ro"
    local KARGS_LR="mem=64M console=ttyS1 $MTD_LR rdinit=/init"
    local KARGS_LR_PREP="$MEMORY $MTD_LR"
    local LR_LOADER_QEMU=(qemu-system-mips -M malta -cpu 24Kc -m 256 -display none -monitor none
                          -no-reboot -vga none -kernel "$loader")
    local LR_REC_QEMU=(qemu-system-mips -M malta -cpu 24Kc -m 256 -display none -monitor none
                       -no-reboot -vga none -kernel "$rec_elf")
    local LR_NORESCUE_QEMU=(qemu-system-mips -M malta -cpu 24Kc -m 256 -display none -monitor none
                       -no-reboot -vga none -kernel "$norescue_elf")

    # Loud prerequisites (never skip)
    local req
    for req in "$KERNEL" "$BUSYBOX" "$loader" "$loader_uimg" "$rec_elf" "$rec_uimg" "$norescue_elf" \
               "$stage2_uimg" "$stage2_tar" "$OUT_DIR/qemu-stage2-id" \
               "$OUT_DIR/qemu-core.sqfs" "$OUT_DIR/qemu-core-pack-id" \
               "$slim_root" "$stock_tar" "$OUT_DIR/k6-stage" "$OUT_DIR/mtdflash" \
               "$hub_loader" "$hub_rec" "$hub_stage2_tar" "$hub_core" "$hub_dongle" \
               "$OUT_DIR/harmony-hub-k6s2.uImage" \
               "$OUT_DIR/k6s2-core-pack-id" "$OUT_DIR/k6s2-dongle-pack-id" \
               "$OUT_DIR/rcS.local" "$OUT_DIR/init.sh" "$OUT_DIR/dropbearmulti" \
               "$OUT_DIR/busybox" "$OUT_DIR/codex_webui" "$OUT_DIR/plugin-service" \
               "$OUT_DIR/codex_ble" "$OUT_DIR/melodious-usbd" "$OUT_DIR/usb_port_service.sh" "$OUT_DIR/recovery_ap.sh" \
               "$OUT_DIR/qemu-test-modules/sd_mod.ko"; do
        [ -s "$req" ] || { echo "layout-r: missing prerequisite $req" >&2; return 1; }
    done
    [ -n "${HUB1_BACKUP:-}" ] && [ -f "$HUB1_BACKUP/mtd4.bin" ] ||
        { echo "layout-r: set HUB1_BACKUP to a full Hub 1 flash backup" >&2; return 1; }
    (cd "$BACKUP" && sha256sum -c --quiet SHA256SUMS.txt) || { echo "layout-r: Hub 2 backup SHA256 mismatch" >&2; exit 1; }

    stage2_id=$(cat "$OUT_DIR/qemu-stage2-id")
    core_pack_id=$(cat "$OUT_DIR/qemu-core-pack-id")

    local lr_blank="$T/lr-blank.bin" lr_hub_base="$T/lr-hub-base.bin"
    local lr_staged="$T/lr-staged.bin" lr_boot1="$T/lr-boot1.after"
    local lr_corrupt="$T/lr-corrupt.bin" lr_missing="$T/lr-missing.bin"
    local lr_dblcorrupt="$T/lr-dblcorrupt.bin" lr_reflashed="$T/lr-reflashed.bin"
    local lr_cut_malta="$T/lr-cut-malta.bin" lr_cut_hub="$T/lr-cut-hub.bin"
    local lr_corruptcore="$T/lr-corruptcore.bin" lr_reqplanted="$T/lr-reqplanted.bin" lr_reckey="$T/lr-reckey.bin"
    local lr_fr1="$T/lr-fr1.after" hub2_data_tar="$T/lr-hub2-data.tar"
    local hub1_flash="$T/lr-hub1-stock.bin" hub1_data_img="$T/lr-hub1-data.img"
    local hub1_data_tar="$T/lr-hub1-data.tar" lr_hub1_out="$T/lr-hub1-budget.bin"

    # 0. Assemble clean 16 MiB Layout R flash images (Malta + real Hub) and Hub 2 data tar.
    # mtd1 holds harmony-hub-loader-layout-r.uImage (<= 960 KiB) in both images; Malta QEMU boots
    # vmlinux-malta-loader ELF directly, while Proof 4 verifies U-Boot bootm fallback from a cut
    # mtd1 into mtd2 on both the real Hub recovery uImage and vmlinux-malta-recovery.uImage.
    python3 - "$BACKUP" "$hub_loader" "$rec_uimg" "$slim_root" "$lr_blank" \
               "$hub_loader" "$hub_rec" "$lr_hub_base" "$stock_tar" "$hub2_data_tar" <<'PY'
import os, sys, tarfile

(backup, m_loader, m_rec, slim_root, out_malta,
 h_loader, h_rec, out_hub, stock_tar, hub2_data_tar) = sys.argv[1:11]

PARTS = [
    ('u-boot',   0x000000, 0x010000),
    ('loader',   0x010000, 0x0f0000),
    ('recovery', 0x100000, 0x1b0000),
    ('root',     0x2b0000, 0x310000),
    ('data',     0x5c0000, 0x590000),
    ('store',    0xb50000, 0x4a0000),
    ('mfg',      0xff0000, 0x010000),
]
assert sum(s for _, _, s in PARTS) == 0x1000000
for i in range(len(PARTS) - 1):
    assert PARTS[i][1] + PARTS[i][2] == PARTS[i+1][1], f'gap at {PARTS[i][0]}'

def build_img(loader_path, rec_path, out_path):
    img = bytearray(b'\xff' * 0x1000000)
    slots = [
        ('u-boot',   0x000000, 0x010000, os.path.join(backup, 'mtd0.bin')),
        ('loader',   0x010000, 0x0f0000, loader_path),
        ('recovery', 0x100000, 0x1b0000, rec_path),
        ('root',     0x2b0000, 0x310000, slim_root),
        ('mfg',      0xff0000, 0x010000, os.path.join(backup, 'mtd6.bin')),
    ]
    for name, off, limit, path in slots:
        data = open(path, 'rb').read()
        assert len(data) <= limit, f'{name}: {len(data)} > {limit}'
        img[off:off + len(data)] = data
    with open(out_path, 'wb') as f:
        f.write(img)

build_img(m_loader, m_rec, out_malta)
build_img(h_loader, h_rec, out_hub)

# Extract Hub 2's stock data/ tree from stock-fs.tar with leading "data/" stripped.
with tarfile.open(stock_tar, 'r') as src, tarfile.open(hub2_data_tar, 'w') as dst:
    for m in src:
        if m.name == 'data' or not m.name.startswith('data/'):
            continue
        rel = m.name[len('data/'):]
        if not rel:
            continue
        fobj = src.extractfile(m) if m.isfile() else None
        m2 = tarfile.TarInfo(name=rel)
        m2.type = m.type
        m2.mode = m.mode
        m2.uid = m.uid
        m2.gid = m.gid
        m2.size = m.size if m.isfile() else 0
        m2.mtime = m.mtime
        m2.linkname = m.linkname
        dst.addfile(m2, fobj)
print('RESULT lr_images_assembled=OK')
PY

    lr_fixture_run() { # $1 mode, $2 in_flash, $3 out_flash, $4 name, $5 kargs
        local mode="$1" inf="$2" outf="$3" name="$4" fkargs="$5"
        local dir="$T/$name" cpio="$T/$name.cpio"
        initramfs "$dir" "$HERE/layout_r_fixture.sh" "$cpio" \
            sh mount umount mkdir rm cp cat grep awk df sync sleep ln realpath mktemp flock \
            rmdir mv wc sed printf dd sha256sum tar chmod poweroff
        mkdir -p "$dir/fixture/payload" "$dir/fixture/stage2" "$dir/fixture/packs"
        printf '%s\n' "$mode" > "$dir/fixture/mode"
        cp "$OUT_DIR/k6-stage" "$HERE/../tools/stage-stage2.sh" "$HERE/../tools/stage-pack.sh" \
           "$HERE/../tools/stage-recovery-key.sh" "$dir/fixture/"
        if [ "$mode" = prep-hub2 ]; then
            cp "$hub2_data_tar" "$dir/fixture/hub2-data.tar"
            cp "$OUT_DIR/qemu-core.sqfs" "$dir/fixture/packs/core.sqfs"
            cp "$OUT_DIR/qemu-core-pack-id" "$dir/fixture/expected-pack-id"
            tar -C "$dir/fixture/stage2" -xf "$stage2_tar"
            for f in rcS.local init.sh codex_breadcrumb.sh offline_egress_guard.sh hubd_service.sh \
                     usb_port_service.sh recovery_ap.sh dropbear dropbearkey dropbearmulti \
                     codex_webui plugin-service codex_ble melodious-usbd; do
                cp "$OUT_DIR/$f" "$dir/fixture/payload/$f"
            done
        elif [ "$mode" = budget-hub1 ]; then
            cp "$hub1_data_tar" "$dir/fixture/hub1-data.tar"
            cp "$hub_core" "$dir/fixture/packs/core.sqfs"
            cp "$hub_dongle" "$dir/fixture/packs/dongle.sqfs"
            cp "$OUT_DIR/k6s2-core-pack-id" "$dir/fixture/expected-core-pack-id"
            cp "$OUT_DIR/k6s2-dongle-pack-id" "$dir/fixture/expected-dongle-pack-id"
            tar -C "$dir/fixture/stage2" -xf "$hub_stage2_tar"
            # This PR's payload (the update's mtd4 footprint: every binary,
            # script and Lua file the installer writes into the overlay
            # upper), plus any explicit on-demand plugin fixtures.
            mkdir -p "$dir/fixture/payload-bin"
            for b in codex_ble codex_bt_pair_agent codex_bthid_keyboard codex_dhcpd \
                     codex_hal_ltcp codex_hbus codex_hubd codex_portal codex_usbeth \
                     codex_webui dropbearmulti plugin-service melodious-usbd; do
                cp "$OUT_DIR/$b" "$dir/fixture/payload-bin/$b"
            done
            for s in init.sh ble_service.sh bundled_plugins.sh codex_breadcrumb.sh \
                     hubd_service.sh matter_usb.sh offline_egress_guard.sh recovery_ap.sh \
                     usb_eth_service.sh usb_port_service.sh dropbear dropbearkey rcS.local \
                     netservicestarter.lua codexactivity.lua codexmqtt.lua haautomation.lua; do
                cp "$OUT_DIR/$s" "$dir/fixture/payload/$s"
            done
            mkdir -p "$dir/fixture/plugins1" "$dir/fixture/plugins2" "$dir/fixture/plugins3"
            if [ -d "$OUT_DIR/plugins-budget-extra" ]; then
                # Largest pair first (the reported worst pair), the rest last.
                local mpk n=0
                while read -r mpk; do
                    n=$((n + 1))
                    cp "$mpk" "$dir/fixture/plugins$((n < 3 ? 2 : 3))/"
                done < <(ls -S "$OUT_DIR"/plugins-budget-extra/*.mpk 2>/dev/null || true)
            fi
        fi
        (cd "$dir" && find . | cpio -o -H newc --quiet) > "$cpio"
        rm -f "$outf"
        python3 "$HERE/qemu_run.py" --log "$R/$name.log" --seconds 180 \
            --finish-on "RESULT lr_${mode//-/_}=OK" --pmemsave "$FLASH_ADDR:0x1000000:$outf" -- \
            "${QEMU[@]}" -serial null -serial stdio -initrd "$cpio" \
            -device loader,file="$inf",addr=$FLASH_ADDR,force-raw=on -append "$fkargs"
        guest_result "lr_${mode//-/_}" "$R/$name.log"
    }

    # Populate Hub 2 Layout R mtd4 (stock data + Melodious + SSH keys) and mtd5 (stage-2 + core.sqfs)
    lr_fixture_run prep-hub2 "$lr_blank" "$lr_staged" lr-prep-hub2 "$KARGS_LR_PREP"

    # ---- Proof 1: Normal boot (loader -> stage-2 -> slim_root_extra -> Melodious from mtd4) ----
    rm -f "$lr_boot1"
    local p1_wait='for _i in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15; do grep -q "codex init done" /var/volatile/codex-init.log 2>/dev/null && break; sleep 2; done'
    local p1_slim='test ! -d /lib/modules/2.6.31-g89d565c && test -x /usr/sbin/wpa_supplicant && grep -q " /usr/sbin/wpa_supplicant " /proc/mounts && test -f /ram/codex-wpa3-capable && test -x /usr/bin/hal && test -x /usr/sbin/bluetoothd && test -x /usr/sbin/bccmd && test -x /usr/sbin/hciattach && test -s /lib/firmware/csr8811-a08.psr && test -x /opt/luaworks/luaworks && test -f /opt/lib/luaworks.so && /bin/busybox 2>&1 | grep -q "BusyBox v1.37.0" && test ! -e /data/codex/bin/busybox-extra && echo RESULT lr_slim_userland=O""K'
    # The page is served gzip-encoded, and a request that does not ask for gzip is refused (406):
    # ask for it the way every browser does. \015\012, not \r\n: qemu_run.py turns \r and \n in a
    # --send string into real line ends.
    local p1_mel='grep -q "^overlay / overlay .*upperdir=/data/upper" /proc/mounts && grep -q "codex init done" /var/volatile/codex-init.log && pidof codex_webui >/dev/null && pidof plugin-service >/dev/null && pidof dropbear >/dev/null && printf "GET / HTTP/1.1\015\012Host: 127.0.0.1\015\012Accept-Encoding: gzip\015\012Connection: close\015\012\015\012" | nc 127.0.0.1 8080 | grep -q "HTTP/1.1 200 OK" && echo RESULT lr_melodious_running=O""K'
    # melodious-usbd replaces usbhid (Malta has no UDC: this proves boot, start-up and the absence of
    # stock usbhid/usbmgr only). The daemon waits for a gadget role and UDC, so it is still running.
    local p1_usb='test "$(readlink /usr/bin/usbhid)" = /data/codex/bin/melodious-usbd && test -x /data/codex/bin/melodious-usbd && pidof melodious-usbd >/dev/null && ! grep -q killall /opt/luaworks/works/usbmgr.lua && grep -q getUSBMode /opt/luaworks/works/usbmgr.lua && ! logread | grep -Ei "usb_hid|usbhid|usbmgr|can.t mount /dev/gadget|autoUSBSwap" && echo RESULT lr_usbd_no_stock_usbhid=O""K'
    python3 "$HERE/qemu_run.py" --log "$R/lr-proof1-normal.log" --seconds "$secs" \
        --expect "handing over to stock /sbin/init" --finish-on "RESULT lr_proof1_done=OK" \
        --send '+18:\r' \
        --send "+20:$p1_wait; $p1_slim\r" \
        --send "+24:$p1_mel\r" \
        --send "+27:$p1_usb; echo RESULT lr_proof1_done=O\"\"K\r" \
        --pmemsave "$FLASH_ADDR:0x1000000:$lr_boot1" -- \
        "${LR_LOADER_QEMU[@]}" -nic none -serial null -serial stdio \
        -device loader,file="$lr_staged",addr=$FLASH_ADDR,force-raw=on -append "$KARGS_LR"
    grep -aF "k6-loader: verified active stage-2 $stage2_id" "$R/lr-proof1-normal.log"
    grep -aF "core pack $core_pack_id verified by SHA-256 and mounted read-only" "$R/lr-proof1-normal.log"
    grep -aF "handing over to stock /sbin/init" "$R/lr-proof1-normal.log"
    guest_result lr_slim_userland "$R/lr-proof1-normal.log"
    guest_result lr_melodious_running "$R/lr-proof1-normal.log"
    guest_result lr_usbd_no_stock_usbhid "$R/lr-proof1-normal.log"
    guest_result lr_proof1_done "$R/lr-proof1-normal.log"
    python3 - "$lr_staged" "$lr_boot1" <<'PY' | tee -a "$R/lr-proof1-normal.log"
import sys
a, b = open(sys.argv[1], 'rb').read(), open(sys.argv[2], 'rb').read()
parts = [(0x0, 0x10000), (0x10000, 0xf0000), (0x100000, 0x1b0000), (0x2b0000, 0x310000),
         (0x5c0000, 0x590000), (0xb50000, 0x4a0000), (0xff0000, 0x10000)]
changed = [i for i, (o, s) in enumerate(parts) if a[o:o+s] != b[o:o+s]]
assert changed == [4], f'Proof 1 changed unexpected partitions: {changed}'
print('RESULT lr_proof1_only_mtd4_changed=OK')
PY

    # ---- Proof 2: Corrupt / Missing stage-2 + 2s button window -> mtd2 recovery; double-corrupt -> fault_halt ----
    lr_fixture_run corrupt-stage2 "$lr_boot1" "$lr_corrupt" lr-corrupt-stage2 "$KARGS_LR_PREP"
    lr_fixture_run missing-stage2 "$lr_boot1" "$lr_missing" lr-missing-stage2 "$KARGS_LR_PREP"

    # 2a. Corrupt stage-2 -> loader kexecs mtd2 recovery; verify configfs WINNCM, 192.168.76.1,
    #     udhcpd, httpd, zero MTD mounts, and key-only Dropbear SSH login (and refusal without key).
    local p2_chk='! grep -q "mtdblock" /proc/mounts && echo RESULT lr_rec_zero_mtd=O""K; G=/sys/kernel/config/usb_gadget/harmony; [ "$(cat $G/os_desc/use)" = "1" ] && [ "$(cat $G/os_desc/qw_sign)" = "MSFT100" ] && [ "$(cat $G/functions/ncm.usb0/os_desc/interface.ncm/compatible_id)" = "WINNCM" ] && echo RESULT lr_rec_winncm=O""K; ifconfig eth0 | grep -q "192.168.76.1" && pidof udhcpd >/dev/null && pidof httpd >/dev/null && pidof dropbearmulti >/dev/null && ps | grep -q "[d]ropbear -s -g" && echo RESULT lr_rec_services=O""K; mount -t jffs2 -o ro /dev/mtdblock4 /mnt/ro && ([ -f /mnt/ro/upper/.qemu-client-key ] && cp /mnt/ro/upper/.qemu-client-key /tmp/ck || cp /mnt/ro/.qemu-client-key /tmp/ck) && umount /mnt/ro && /sbin/dropbearmulti dbclient -y -y -i /tmp/ck root@192.168.76.1 "echo RESULT lr_rec_ssh_key=O\"\"K"; /sbin/dropbearmulti dropbearkey -t ed25519 -f /tmp/badk >/dev/null 2>&1 && ! /sbin/dropbearmulti dbclient -y -y -i /tmp/badk root@192.168.76.1 true </dev/null >/dev/null 2>&1 && echo RESULT lr_rec_ssh_badkey_refused=O""K; echo RESULT lr_proof2a_done=O""K'
    python3 "$HERE/qemu_run.py" --log "$R/lr-proof2a-corrupt.log" --seconds 90 \
        --expect "recovery ready" --finish-on "RESULT lr_proof2a_done=OK" \
        --send '+2:\r' --send "+4:$p2_chk\r" -- \
        "${LR_LOADER_QEMU[@]}" -netdev user,id=n0,net=192.168.76.0/24,host=192.168.76.2 -device pcnet,netdev=n0,romfile= \
        -serial null -serial stdio \
        -device loader,file="$lr_corrupt",addr=$FLASH_ADDR,force-raw=on -append "$KARGS_LR"
    grep -aF "no valid stage-2 kernel on store; falling back to mtd2 recovery" "$R/lr-proof2a-corrupt.log"
    grep -aF "k6-recovery: Layout R mtd2 USB CDC-NCM recovery starting" "$R/lr-proof2a-corrupt.log"
    grep -aF "k6-recovery: key-only Dropbear SSH listening on :22 (keys from mtd4)" "$R/lr-proof2a-corrupt.log"
    guest_result lr_rec_zero_mtd "$R/lr-proof2a-corrupt.log"
    guest_result lr_rec_winncm "$R/lr-proof2a-corrupt.log"
    guest_result lr_rec_services "$R/lr-proof2a-corrupt.log"
    guest_result lr_rec_ssh_key "$R/lr-proof2a-corrupt.log"
    guest_result lr_rec_ssh_badkey_refused "$R/lr-proof2a-corrupt.log"

    # 2b. Missing stage-2 -> loader kexecs mtd2 recovery
    python3 "$HERE/qemu_run.py" --log "$R/lr-proof2b-missing.log" --seconds 60 \
        --finish-on "recovery ready" -- \
        "${LR_LOADER_QEMU[@]}" -netdev user,id=n0,net=192.168.76.0/24,host=192.168.76.2 -device pcnet,netdev=n0,romfile= \
        -serial null -serial stdio \
        -device loader,file="$lr_missing",addr=$FLASH_ADDR,force-raw=on -append "$KARGS_LR"
    grep -aF "falling back to mtd2 recovery" "$R/lr-proof2b-missing.log"
    grep -aF "k6-recovery: Layout R mtd2 USB CDC-NCM recovery starting" "$R/lr-proof2b-missing.log"
    echo "RESULT lr_proof2b_missing_to_recovery=OK"

    # 2c. 2-second button window (on healthy flash) -> loader kexecs mtd2 recovery
    python3 "$HERE/qemu_run.py" --log "$R/lr-proof2c-button.log" --seconds 60 \
        --finish-on "recovery ready" -- \
        "${LR_LOADER_QEMU[@]}" -netdev user,id=n0,net=192.168.76.0/24,host=192.168.76.2 -device pcnet,netdev=n0,romfile= \
        -serial null -serial stdio \
        -device loader,file="$lr_boot1",addr=$FLASH_ADDR,force-raw=on -append "$KARGS_LR k6.test_button=1"
    grep -aF "Pair button pressed during 2 s loader window" "$R/lr-proof2c-button.log"
    grep -aF "k6-recovery: Layout R mtd2 USB CDC-NCM recovery starting" "$R/lr-proof2c-button.log"
    echo "RESULT lr_proof2c_button_window=OK"

    # 2d. Double-corrupt (corrupt stage-2 + bit flip in mtd2 recovery) -> red-LED fault_halt, zero panic
    python3 - "$lr_corrupt" "$lr_dblcorrupt" <<'PY'
import sys
d = bytearray(open(sys.argv[1], 'rb').read())
d[0x100000 + 256] ^= 0xFF
open(sys.argv[2], 'wb').write(d)
PY
    python3 "$HERE/qemu_run.py" --log "$R/lr-proof2d-doublecorrupt.log" --seconds 20 \
        --expect "entering safe fault halt" -- \
        "${LR_LOADER_QEMU[@]}" -nic none -serial null -serial stdio \
        -device loader,file="$lr_dblcorrupt",addr=$FLASH_ADDR,force-raw=on -append "$KARGS_LR"
    grep -aF "ERROR: both stage-2 and mtd2 recovery failed verification" "$R/lr-proof2d-doublecorrupt.log"
    grep -aF "entering safe fault halt" "$R/lr-proof2d-doublecorrupt.log"
    ! grep -aq "Kernel panic" "$R/lr-proof2d-doublecorrupt.log"
    echo "RESULT lr_proof2d_doublecorrupt_halt=OK"

    # ---- Proof 2e: norescue stage-2 with corrupt root/data/core writes the one-shot
    # recovery-request and reboots; the loader honors a planted request ahead of stage-2
    # and recovery clears it. A corrupt store too means the request cannot be written:
    # the old halt stays, with no reboot loop. ----
    lr_fixture_run corrupt-core "$lr_boot1" "$lr_corruptcore" lr-corrupt-core "$KARGS_LR_PREP"
    lr_fixture_run plant-recovery-request "$lr_boot1" "$lr_reqplanted" lr-plant-recovery-request "$KARGS_LR_PREP"
    python3 - "$lr_boot1" "$T/lr-corrupt-root.bin" "$T/lr-corrupt-data.bin" "$T/lr-corrupt-rootstore.bin" <<'PYEOF'
import sys
src = open(sys.argv[1], 'rb').read()
def wipe(path, offs):
    d = bytearray(src)
    for o, b in offs:
        d[o:o + 0x10000] = bytes([b]) * 0x10000
    open(path, 'wb').write(d)
# Zeroing kills the SquashFS magic; JFFS2 still mounts zeroed blocks, so the
# data/store corruptions fill with garbage instead.
wipe(sys.argv[2], [(0x2b0000, 0x00)])
# JFFS2 mounts around a few bad blocks; an unmountable data/store means the
# whole partition is garbage.
wipe(sys.argv[3], [(o, 0xa5) for o in range(0x5c0000, 0xb50000, 0x10000)])
wipe(sys.argv[4], [(0x2b0000, 0x00)] + [(o, 0xa5) for o in range(0xb50000, 0xff0000, 0x10000)])
PYEOF
    lr_norescue_case() { # $1 name, $2 flash
        python3 "$HERE/qemu_run.py" --log "$R/lr-proof2e-$1.log" --seconds 60 \
            --expect "recovery-request written and verified" -- \
            "${LR_NORESCUE_QEMU[@]}" -nic none -serial null -serial stdio \
            -device loader,file="$2",addr=$FLASH_ADDR,force-raw=on -append "$KARGS_LR"
        grep -aF "recovery-request written and verified; rebooting into the loader" "$R/lr-proof2e-$1.log"
        echo "RESULT lr_proof2e_${1}_request=OK"
    }
    lr_norescue_case root "$T/lr-corrupt-root.bin"
    lr_norescue_case data "$T/lr-corrupt-data.bin"
    lr_norescue_case core "$lr_corruptcore"
    python3 "$HERE/qemu_run.py" --log "$R/lr-proof2e-rootstore.log" --seconds 45 \
        --expect "PID 1 halting safely" -- \
        "${LR_NORESCUE_QEMU[@]}" -nic none -serial null -serial stdio \
        -device loader,file="$T/lr-corrupt-rootstore.bin",addr=$FLASH_ADDR,force-raw=on -append "$KARGS_LR"
    grep -aF "recovery-request: store not mountable; keeping current recovery path" "$R/lr-proof2e-rootstore.log"
    echo "RESULT lr_proof2e_request_failure_halts=OK"
    local p2e_chk='! grep -q "mtdblock" /proc/mounts && echo RESULT lr_rec_handoff_zero_mtd=O""K; mount -t jffs2 -o ro /dev/mtdblock5 /mnt/ro && test ! -e /mnt/ro/kernel6/boot/recovery-request && echo RESULT lr_rec_request_cleared=O""K; umount /mnt/ro 2>/dev/null; echo RESULT lr_proof2e_done=O""K'
    python3 "$HERE/qemu_run.py" --log "$R/lr-proof2e-planted.log" --seconds 60 \
        --expect "recovery ready" --finish-on "RESULT lr_proof2e_done=OK" \
        --send '+2:\r' --send "+4:$p2e_chk\r" -- \
        "${LR_LOADER_QEMU[@]}" -netdev user,id=n0,net=192.168.76.0/24,host=192.168.76.2 -device pcnet,netdev=n0,romfile= \
        -serial null -serial stdio \
        -device loader,file="$lr_reqplanted",addr=$FLASH_ADDR,force-raw=on -append "$KARGS_LR"
    grep -aF "recovery-request on store; entering mtd2 recovery ahead of stage-2 pointers" "$R/lr-proof2e-planted.log"
    grep -aF "k6-recovery: cleared recovery-request on store" "$R/lr-proof2e-planted.log"
    guest_result lr_rec_handoff_zero_mtd "$R/lr-proof2e-planted.log"
    guest_result lr_rec_request_cleared "$R/lr-proof2e-planted.log"
    echo "RESULT lr_proof2e_planted_to_recovery=OK"

    # ---- Proof 2f: a direct RAM boot of the recovery image (no loader
    # handoff) must not attempt a writable flash mount or change one flash
    # byte, over stock and two-slot 16 MiB fixtures with no request and with
    # a leftover recovery-request.new, and over a readable Layout R store
    # holding a final request nobody honored. No flash or restore HTTP
    # calls are made in any of these boots. ----
    lr_direct_rec_check() { # $1 name, $2 flash, $3 guest check (or ""), $4 done result (or "")
        rm -f "$T/$1.after"
        if [ -n "$3" ]; then
            python3 "$HERE/qemu_run.py" --log "$R/$1.log" --seconds 60 \
                --expect "recovery ready" --finish-on "RESULT $4=OK" \
                --send '+2:\r' --send "+4:$3\r" \
                --pmemsave "$FLASH_ADDR:0x1000000:$T/$1.after" -- \
                "${LR_REC_QEMU[@]}" -netdev user,id=n0,net=192.168.76.0/24,host=192.168.76.2 -device pcnet,netdev=n0,romfile= \
                -serial null -serial stdio \
                -device loader,file="$2",addr=$FLASH_ADDR,force-raw=on -append "$KARGS_LR"
        else
            python3 "$HERE/qemu_run.py" --log "$R/$1.log" --seconds 60 \
                --finish-on "recovery ready" \
                --pmemsave "$FLASH_ADDR:0x1000000:$T/$1.after" -- \
                "${LR_REC_QEMU[@]}" -netdev user,id=n0,net=192.168.76.0/24,host=192.168.76.2 -device pcnet,netdev=n0,romfile= \
                -serial null -serial stdio \
                -device loader,file="$2",addr=$FLASH_ADDR,force-raw=on -append "$KARGS_LR"
        fi
        grep -aF "k6-recovery: Layout R mtd2 USB CDC-NCM recovery starting" "$R/$1.log"
        grep -aF "no loader recovery-request handoff; flash left read-only" "$R/$1.log"
        ! grep -aq "cleared recovery-request on store" "$R/$1.log"
        python3 - "$2" "$T/$1.after" "$1" <<'PYEOF' | tee -a "$R/$1.log"
import hashlib, sys
a = open(sys.argv[1], 'rb').read()
b = open(sys.argv[2], 'rb').read()
print('fixture %s before sha256=%s' % (sys.argv[3], hashlib.sha256(a).hexdigest()))
print('fixture %s after  sha256=%s' % (sys.argv[3], hashlib.sha256(b).hexdigest()))
assert len(a) == len(b) == 0x1000000 and a == b, 'direct recovery boot changed flash bytes'
print('RESULT lr_direct_flash_unchanged=OK')
PYEOF
        guest_result lr_direct_flash_unchanged "$R/$1.log"
    }
    local p2f_new_chk='mount -t jffs2 -o ro /dev/mtdblock5 /mnt/ro && test -e /mnt/ro/kernel6/boot/recovery-request.new && echo RESULT lr_leftover_new_kept=O""K; umount /mnt/ro 2>/dev/null; echo RESULT lr_2f_new_done=O""K'
    local p2f_req_chk='mount -t jffs2 -o ro /dev/mtdblock5 /mnt/ro && test -s /mnt/ro/kernel6/boot/recovery-request && echo RESULT lr_request_kept=O""K; umount /mnt/ro 2>/dev/null; echo RESULT lr_2f_req_done=O""K'
    flash_image "$T/lr-stock-direct.bin"
    lr_direct_rec_check lr-2f-stock-noreq "$T/lr-stock-direct.bin" "" ""
    echo "RESULT lr_proof2f_stock_no_request=OK"
    lr_fixture_run plant-leftover-new "$T/lr-stock-direct.bin" "$T/lr-stock-new.bin" lr-plant-leftover-new-stock "$KARGS_LR_PREP"
    lr_direct_rec_check lr-2f-stock-new "$T/lr-stock-new.bin" "$p2f_new_chk" lr_2f_new_done
    guest_result lr_leftover_new_kept "$R/lr-2f-stock-new.log"
    echo "RESULT lr_proof2f_stock_leftover_new=OK"
    python3 - "$T/lr-stock-direct.bin" "$OUT_DIR/harmony-hub-k6s2.uImage" "$T/lr-twoslot-direct.bin" <<'PYEOF'
import sys
img = bytearray(open(sys.argv[1], 'rb').read())
kern = open(sys.argv[2], 'rb').read()
assert len(kern) <= 0x1e0000, 'two-slot hub uImage does not fit the two stock kernel slots'
img[0x10000:0x10000 + len(kern)] = kern
open(sys.argv[3], 'wb').write(img)
print('RESULT lr_twoslot_image=OK')
PYEOF
    lr_direct_rec_check lr-2f-twoslot-noreq "$T/lr-twoslot-direct.bin" "" ""
    echo "RESULT lr_proof2f_twoslot_no_request=OK"
    lr_fixture_run plant-leftover-new "$T/lr-twoslot-direct.bin" "$T/lr-twoslot-new.bin" lr-plant-leftover-new-twoslot "$KARGS_LR_PREP"
    lr_direct_rec_check lr-2f-twoslot-new "$T/lr-twoslot-new.bin" "$p2f_new_chk" lr_2f_new_done
    guest_result lr_leftover_new_kept "$R/lr-2f-twoslot-new.log"
    echo "RESULT lr_proof2f_twoslot_leftover_new=OK"
    lr_direct_rec_check lr-2f-req-nohandoff "$lr_reqplanted" "$p2f_req_chk" lr_2f_req_done
    guest_result lr_request_kept "$R/lr-2f-req-nohandoff.log"
    echo "RESULT lr_proof2f_request_without_handoff=OK"

    # ---- Proof 3: Recovery HTTP API flashes stage-2 -> normal boot; blank mtd4 HTTP works + /reboot ----
    rm -f "$lr_reflashed"
    python3 "$HERE/qemu_run.py" --log "$R/lr-proof3a-http-flash.log" --seconds 120 \
        --expect "recovery ready" \
        --exec-on-expect "python3 '$HERE/layout_r_http_client.py' --port 18080 --mode full --dongle --no-reboot --stage2 '$stage2_uimg' --sqfs '$slim_root' | tee '$R/lr-proof3a-client.log'" \
        --pmemsave "$FLASH_ADDR:0x1000000:$lr_reflashed" -- \
        "${LR_LOADER_QEMU[@]}" -netdev user,id=n0,net=192.168.76.0/24,host=192.168.76.2,hostfwd=tcp:127.0.0.1:18080-192.168.76.1:80 \
        -device pcnet,netdev=n0,romfile= -serial null -serial stdio \
        -device loader,file="$lr_corrupt",addr=$FLASH_ADDR,force-raw=on -append "$KARGS_LR"
    guest_result rec_http_page "$R/lr-proof3a-client.log"
    guest_result rec_http_status "$R/lr-proof3a-client.log"
    guest_result rec_http_guards "$R/lr-proof3a-client.log"
    guest_result rec_http_flash_stage2 "$R/lr-proof3a-client.log"
    guest_result rec_http_flash_dongle "$R/lr-proof3a-client.log"

    # 3b. Cold-boot loader on the recovery-flashed image -> normal boot + Melodious running!
    python3 "$HERE/qemu_run.py" --log "$R/lr-proof3b-postflash.log" --seconds "$secs" \
        --expect "handing over to stock /sbin/init" --finish-on "RESULT lr_proof3b_done=OK" \
        --send '+18:\r' \
        --send "+20:$p1_wait; $p1_mel; echo RESULT lr_proof3b_done=O\"\"K\r" -- \
        "${LR_LOADER_QEMU[@]}" -nic none -serial null -serial stdio \
        -device loader,file="$lr_reflashed",addr=$FLASH_ADDR,force-raw=on -append "$KARGS_LR"
    grep -aF "k6-loader: verified active stage-2 $stage2_id" "$R/lr-proof3b-postflash.log"
    guest_result lr_melodious_running "$R/lr-proof3b-postflash.log"
    guest_result lr_proof3b_done "$R/lr-proof3b-postflash.log"

    # 3c. Blank mtd4 & mtd5 (no SSH keys anywhere): SSH disabled_no_keys, HTTP 200, POST /reboot works!
    python3 "$HERE/qemu_run.py" --log "$R/lr-proof3c-nokeys.log" --seconds 60 \
        --expect "recovery ready" \
        --exec-on-expect "python3 '$HERE/layout_r_http_client.py' --port 18081 --mode no-keys | tee '$R/lr-proof3c-client.log'" \
        --finish-on "reboot: Restarting system" -- \
        "${LR_LOADER_QEMU[@]}" -netdev user,id=n0,net=192.168.76.0/24,host=192.168.76.2,hostfwd=tcp:127.0.0.1:18081-192.168.76.1:80 \
        -device pcnet,netdev=n0,romfile= -serial null -serial stdio \
        -device loader,file="$lr_blank",addr=$FLASH_ADDR,force-raw=on -append "$KARGS_LR"
    guest_result rec_nokeys_http_ok "$R/lr-proof3c-client.log"
    guest_result rec_http_reboot "$R/lr-proof3c-client.log"
    grep -aF "reboot: Restarting system" "$R/lr-proof3c-nokeys.log"
    echo "RESULT lr_proof3c_reboot_verified=OK"

    # ---- Proof 3d: POST /restore-stock restores both real backups byte-identically.
    # The guest kernel is limited to mem=64M (KARGS_LR), the tar is the only copy
    # held, and the final NOR image is compared against the backup members and
    # must select stock slot 1 in the U-Boot simulation. ----
    python3 - "$HUB1_BACKUP" "$T/lr-hub1-stock.tar" "$BACKUP" "$T/lr-hub2-stock.tar" <<'PYEOF'
import os, sys, tarfile
for src, out in ((sys.argv[1], sys.argv[2]), (sys.argv[3], sys.argv[4])):
    with tarfile.open(out, 'w', format=tarfile.USTAR_FORMAT) as tf:
        for i in range(7):
            tf.add(os.path.join(src, 'mtd%d.bin' % i), arcname='mtd%d.bin' % i)
print('RESULT lr_stock_tars=OK')
PYEOF
    lr_restore_run() { # $1 tar, $2 backup dir, $3 name, $4 port, $5 start image (default: blank Layout R)
        # The verify-only mtd0/mtd6 members must match the starting flash, so
        # start from the chosen Layout R image with this backup's own mtd0/mtd6.
        python3 - "${5:-$lr_blank}" "$2" "$T/$3.start" <<'PYEOF2'
import os, sys
img = bytearray(open(sys.argv[1], 'rb').read())
for i, off in ((0, 0x0), (6, 0xff0000)):
    member = open(os.path.join(sys.argv[2], 'mtd%d.bin' % i), 'rb').read()
    img[off:off + len(member)] = member
open(sys.argv[3], 'wb').write(img)
PYEOF2
        rm -f "$T/$3.after"
        python3 "$HERE/qemu_run.py" --log "$R/$3.log" --seconds 300 \
            --expect "recovery ready" \
            --exec-on-expect "python3 '$HERE/layout_r_http_client.py' --port $4 --mode restore --no-reboot --restore-tar '$1' | tee '$R/$3-client.log'" \
            --pmemsave "$FLASH_ADDR:0x1000000:$T/$3.after" -- \
            "${LR_REC_QEMU[@]}" -netdev user,id=n0,net=192.168.76.0/24,host=192.168.76.2,hostfwd=tcp:127.0.0.1:$4-192.168.76.1:80 \
            -device pcnet,netdev=n0,romfile= -serial null -serial stdio \
            -device loader,file="$T/$3.start",addr=$FLASH_ADDR,force-raw=on -append "$KARGS_LR"
        guest_result rec_http_restore_stock "$R/$3-client.log"
        grep -aE "Memory: [0-9]+K/[0-9]+K available" "$R/$3.log" | head -n 1 || true
        python3 - "$2" "$T/$3.after" <<'PYEOF'
import os, sys
backup, after = sys.argv[1], sys.argv[2]
img = open(after, 'rb').read()
assert len(img) == 0x1000000, 'restored flash is not 16 MiB'
for i, off in enumerate((0x0, 0x10000, 0x100000, 0x1f0000, 0x5f0000, 0xaf0000, 0xff0000)):
    member = open(os.path.join(backup, 'mtd%d.bin' % i), 'rb').read()
    assert img[off:off + len(member)] == member, 'mtd%d does not match the backup' % i
print('RESULT lr_restore_nor_matches=OK')
PYEOF
        python3 "$HERE/uboot_bootm_sim.py" --flash "$T/$3.after" --expect-slot 1 | tee "$R/$3-uboot.log"
        guest_result uboot_sim "$R/$3-uboot.log"
        echo "RESULT $3=OK"
    }
    lr_restore_run "$T/lr-hub1-stock.tar" "$HUB1_BACKUP" lr-proof3d-hub1 18083
    lr_restore_run "$T/lr-hub2-stock.tar" "$BACKUP" lr-proof3d-hub2 18084
    # Same restore starting from a live Layout R store (staged stage-2 with
    # a live active pointer), not only the blank store above: quiesce must
    # rename the real pointers in the guest before the first raw write.
    lr_restore_run "$T/lr-hub2-stock.tar" "$BACKUP" lr-proof3d-live 18086 "$lr_boot1"

    # ---- Proof 3e: recovery key provisioned on mtd5 survives an mtd4 erase ----
    lr_fixture_run recovery-key "$lr_boot1" "$lr_reckey" lr-recovery-key "$KARGS_LR_PREP"
    python3 "$HERE/qemu_run.py" --log "$R/lr-proof3e-mtd5key.log" --seconds 60 \
        --expect "recovery ready" \
        --exec-on-expect "python3 '$HERE/layout_r_http_client.py' --port 18085 --mode mtd5-keys | tee '$R/lr-proof3e-client.log'" \
        --finish-on "reboot: Restarting system" -- \
        "${LR_LOADER_QEMU[@]}" -netdev user,id=n0,net=192.168.76.0/24,host=192.168.76.2,hostfwd=tcp:127.0.0.1:18085-192.168.76.1:80 \
        -device pcnet,netdev=n0,romfile= -serial null -serial stdio \
        -device loader,file="$lr_reckey",addr=$FLASH_ADDR,force-raw=on -append "$KARGS_LR k6.test_button=1"
    guest_result rec_mtd5key_http_ok "$R/lr-proof3e-client.log"
    guest_result rec_http_reboot "$R/lr-proof3e-client.log"
    echo "RESULT lr_proof3e_mtd5_key=OK"

    # ---- Proof 4: Cut mtd1 write -> U-Boot bootm 0x9f010000 ; bootm 0x9f100000 falls into mtd2 recovery ----
    python3 - "$lr_boot1" "$lr_cut_malta" "$lr_hub_base" "$lr_cut_hub" <<'PY'
import sys
for src, dst in ((sys.argv[1], sys.argv[2]), (sys.argv[3], sys.argv[4])):
    d = bytearray(open(src, 'rb').read())
    # Cut header-last mtd1 write: eraseblock 0 (0x010000..0x020000) erased to 0xFF, tail intact.
    d[0x010000:0x020000] = b'\xff' * 0x10000
    open(dst, 'wb').write(d)
PY
    echo "=== U-Boot bootm fallback simulation on REAL Hub 16 MiB Layout R image (cut mtd1) ==="
    python3 "$HERE/uboot_bootm_sim.py" --flash "$lr_cut_hub" --expect-slot 2 | tee "$R/lr-proof4-uboot-hub.log"
    guest_result uboot_sim "$R/lr-proof4-uboot-hub.log"
    echo "=== U-Boot bootm fallback simulation on Malta 16 MiB Layout R image (cut mtd1) ==="
    python3 "$HERE/uboot_bootm_sim.py" --flash "$lr_cut_malta" --expect-slot 2 | tee "$R/lr-proof4-uboot-malta.log"
    guest_result uboot_sim "$R/lr-proof4-uboot-malta.log"
    # Boot the winning mtd2 recovery kernel directly on the cut-mtd1 16 MiB flash image.
    python3 "$HERE/qemu_run.py" --log "$R/lr-proof4-recboot.log" --seconds 60 \
        --finish-on "recovery ready" -- \
        "${LR_REC_QEMU[@]}" -netdev user,id=n0,net=192.168.76.0/24,host=192.168.76.2 -device pcnet,netdev=n0,romfile= \
        -serial null -serial stdio \
        -device loader,file="$lr_cut_malta",addr=$FLASH_ADDR,force-raw=on -append "$KARGS_LR"
    grep -aF "k6-recovery: Layout R mtd2 USB CDC-NCM recovery starting" "$R/lr-proof4-recboot.log"
    echo "RESULT lr_proof4_cut_mtd1_to_recovery=OK"

    # ---- Proof 5: Factory reset erases ONLY mtd4, zero collision with 2s loader button window ----
    rm -f "$lr_fr1"
    local gone='test ! -e /k6-factory-reset-marker && test ! -e /data/k6-factory-reset-marker && test ! -e /data/upper/k6-factory-reset-marker'
    # Include k6.test_button=1 alongside factoryreset to prove cold-boot Pair hold stays factoryreset
    # and NEVER triggers the 2s loader recovery window.
    python3 "$HERE/qemu_run.py" --log "$R/lr-proof5-fr1.log" --seconds "$secs" \
        --expect "handing over to stock /sbin/init" --finish-on "RESULT lr_fr1_done=OK" \
        --send '+18:\r' \
        --send "+20:$gone && echo RESULT lr_fr1_done=O\"\"K\r" \
        --pmemsave "$FLASH_ADDR:0x1000000:$lr_fr1" -- \
        "${LR_LOADER_QEMU[@]}" -nic none -serial null -serial stdio \
        -device loader,file="$lr_boot1",addr=$FLASH_ADDR,force-raw=on \
        -append "$KARGS_LR factoryreset k6.test_button=1"
    grep -aF "factory reset requested at boot: erasing data (mtd4) only" "$R/lr-proof5-fr1.log"
    grep -aF "factory reset done; booting into a fresh 6.18 install" "$R/lr-proof5-fr1.log"
    ! grep -aq "booting mtd2 recovery" "$R/lr-proof5-fr1.log"
    guest_result lr_fr1_done "$R/lr-proof5-fr1.log"
    python3 - "$lr_boot1" "$lr_fr1" <<'PY' | tee -a "$R/lr-proof5-fr1.log"
import sys
a, b = open(sys.argv[1], 'rb').read(), open(sys.argv[2], 'rb').read()
parts = [(0x0, 0x10000), (0x10000, 0xf0000), (0x100000, 0x1b0000), (0x2b0000, 0x310000),
         (0x5c0000, 0x590000), (0xb50000, 0x4a0000), (0xff0000, 0x10000)]
changed = [i for i, (o, s) in enumerate(parts) if a[o:o+s] != b[o:o+s]]
assert changed == [4], f'Factory reset changed unexpected partitions: {changed}'
print('RESULT lr_proof5_only_mtd4_changed=OK')
PY
    # Ordinary reboot after factory reset must boot cleanly into fresh 6.18.
    python3 "$HERE/qemu_run.py" --log "$R/lr-proof5-fr2.log" --seconds "$secs" \
        --expect "handing over to stock /sbin/init" --finish-on "RESULT lr_fr2_done=OK" \
        --send '+18:\r' --send "+20:$gone && echo RESULT lr_fr2_done=O\"\"K\r" -- \
        "${LR_LOADER_QEMU[@]}" -nic none -serial null -serial stdio \
        -device loader,file="$lr_fr1",addr=$FLASH_ADDR,force-raw=on -append "$KARGS_LR"
    grep -aF "k6-loader: verified active stage-2 $stage2_id" "$R/lr-proof5-fr2.log"
    ! grep -aq "booting mtd2 recovery\|entering safe fault halt\|Kernel panic" "$R/lr-proof5-fr2.log"
    guest_result lr_fr2_done "$R/lr-proof5-fr2.log"

    # ---- Proof 5b: cold-boot Pair hold released during the confirmation window
    # enters mtd2 recovery instead of wiping mtd4 (finding #9 release guard). ----
    python3 "$HERE/qemu_run.py" --log "$R/lr-proof5b-release.log" --seconds 60 \
        --finish-on "recovery ready" -- \
        "${LR_LOADER_QEMU[@]}" -netdev user,id=n0,net=192.168.76.0/24,host=192.168.76.2 -device pcnet,netdev=n0,romfile= \
        -serial null -serial stdio \
        -device loader,file="$lr_boot1",addr=$FLASH_ADDR,force-raw=on \
        -append "$KARGS_LR factoryreset k6.test_button_release=1"
    grep -aF "Pair released during factoryreset confirmation" "$R/lr-proof5b-release.log"
    grep -aF "k6-recovery: Layout R mtd2 USB CDC-NCM recovery starting" "$R/lr-proof5b-release.log"
    ! grep -aq "factory reset requested at boot" "$R/lr-proof5b-release.log"
    echo "RESULT lr_proof5b_release_to_recovery=OK"

    # ---- Proof 6: Full Hub 1 free-space budget across ALL 7 partitions + real 448 KiB reserve (D18) ----
    cat "$HUB1_BACKUP"/mtd{0,1,2,3,4,5,6}.bin > "$hub1_flash"
    [ "$(stat -c %s "$hub1_flash")" = 16777216 ] || { echo "Error: Hub 1 flash image is not 16 MB" >&2; return 1; }
    local h1dir="$T/lr-h1-ext" h1cpio="$T/lr-h1-ext.cpio"
    # The slim root's own BusyBox (like every layout-r fixture); sd_mod is a
    # module in the trimmed Malta test kernel and the extract needs the IDE
    # disk as /dev/sda (see the fixture's comment).
    initramfs "$h1dir" "$HERE/layout_r_fixture.sh" "$h1cpio" \
        sh mount umount mkdir rm cp cat grep awk df sync sleep ln realpath mktemp flock \
        rmdir mv wc sed printf dd sha256sum tar chmod insmod poweroff
    mkdir -p "$h1dir/fixture"
    printf 'extract-hub1-data\n' > "$h1dir/fixture/mode"
    cp "$OUT_DIR/qemu-test-modules/sd_mod.ko" "$h1dir/fixture/sd_mod.ko"
    (cd "$h1dir" && find . | cpio -o -H newc --quiet) > "$h1cpio"
    rm -f "$hub1_data_img" "$hub1_data_tar" && truncate -s 16M "$hub1_data_img"
    timeout 180 "${QEMU[@]}" -serial stdio -initrd "$h1cpio" \
        -device loader,file="$hub1_flash",addr=$FLASH_ADDR,force-raw=on \
        -drive file="$hub1_data_img",format=raw,if=ide,index=0 \
        -append "$KARGS rdinit=/init" < /dev/null | tee "$R/lr-hub1-extract.log"
    guest_result lr_extract_hub1 "$R/lr-hub1-extract.log"
    python3 - "$hub1_data_img" "$hub1_data_tar" <<'PY'
import sys, tarfile
with tarfile.open(sys.argv[1]) as src, tarfile.open(sys.argv[2], 'w') as dst:
    for m in src:
        dst.addfile(m, src.extractfile(m) if m.isfile() else None)
PY

    lr_fixture_run budget-hub1 "$lr_hub_base" "$lr_hub1_out" lr-budget-hub1 "$KARGS_LR_PREP"
    # The mtd5 dongle reserve (448 KiB, D18) first, so its result is always
    # evaluated and reported; the mtd4 floor below still fails the gate
    # closed on its own (Hub 1 mtd4 is under its floor today, PR #519).
    if grep -aq '^RESULT hub1_lr_dongle_on_store=OK' "$R/lr-budget-hub1.log"; then
        avail=$(sed -n 's/^RESULT lr_mtd5_with_dongle_avail_kib=//p' "$R/lr-budget-hub1.log" | tr -d '\r' | tail -1)
        [ "${avail:-0}" -ge 448 ] || { echo "layout-r: dongle pack fit but left $avail KiB, below the 448 KiB reserve" >&2; return 1; }
    elif grep -aq '^RESULT hub1_lr_dongle_on_store=REFUSED_BY_FLOOR' "$R/lr-budget-hub1.log"; then
        grep -aq 'must keep 448 KiB free' "$R/lr-budget-hub1.log" ||
            { echo "layout-r: dongle pack was refused without the 448 KiB reserve explanation" >&2; return 1; }
    else
        echo "layout-r: no dongle-reserve result in $R/lr-budget-hub1.log" >&2; return 1
    fi
    # The mtd4 floor (1,536 KiB) on the last payload or explicit-install wave:
    # the worst measured case must stay above it. The gate fails loudly when no
    # wave reported.
    local last_avail
    last_avail=$(sed -n 's/^RESULT hub1_lr_mtd4_avail_p[0-9]_kib=\([0-9]*\).*$/\1/p' "$R/lr-budget-hub1.log" | tail -1)
    [ -n "$last_avail" ] || { echo "layout-r: no mtd4 budget wave in $R/lr-budget-hub1.log" >&2; return 1; }
    [ "$last_avail" -ge 1536 ] ||
        { echo "layout-r: Hub 1 mtd4 fell to ${last_avail} KiB free, below the 1,536 KiB floor" >&2; return 1; }
    python3 - "$BACKUP" "$HUB1_BACKUP" "$hub_loader" "$hub_rec" "$slim_root" "$R/lr-budget-hub1.log" <<'PY' | tee "$R/lr-hub1-budget-summary.txt"
import os, re, sys
b2, b1, loader, rec, root, logp = sys.argv[1:7]
log = open(logp, errors='replace').read()
def getv(k):
    m = re.search(rf'^RESULT {k}=([0-9]+)', log, re.M)
    return int(m.group(1)) if m else -1
mtd0_used = os.path.getsize(os.path.join(b1, 'mtd0.bin'))
mtd1_used = os.path.getsize(loader)
mtd2_used = os.path.getsize(rec)
mtd3_used = os.path.getsize(root)
mtd6_used = os.path.getsize(os.path.join(b1, 'mtd6.bin'))
WAVES = [
    ('p0', 'payload only'),
    ('p1', 'update adds no plugins'),
    ('p2', '+ 2 largest on-demand plugins'),
    ('p3', '+ all on-demand plugins'),
]
print("=== Layout R Full Hub 1 Free-Space Budget (all 7 partitions) ===")
print(f"mtd0 u-boot    64 KiB (0x000000): {mtd0_used:7d} B used, {65536 - mtd0_used:7d} B free (stock ro)")
print(f"mtd1 loader   960 KiB (0x010000): {mtd1_used:7d} B used, {983040 - mtd1_used:7d} B free ({(983040 - mtd1_used)/1024:.1f} KiB)")
print(f"mtd2 recovery 1728 KiB (0x100000): {mtd2_used:7d} B used, {1769472 - mtd2_used:7d} B free ({(1769472 - mtd2_used)/1024:.1f} KiB)")
print(f"mtd3 root     3136 KiB (0x2b0000): {mtd3_used:7d} B used, {3211264 - mtd3_used:7d} B free ({(3211264 - mtd3_used)/1024:.1f} KiB)")
for wave, label in WAVES:
    u, a = getv(f'hub1_lr_mtd4_used_{wave}_kib'), getv(f'hub1_lr_mtd4_avail_{wave}_kib')
    if u < 0:
        continue
    floor = 'above' if a >= 1536 else 'BELOW'
    print(f"mtd4 data     5696 KiB (0x5c0000): {u:4d} KiB used, {a:4d} KiB free ({label}; {floor} the 1,536 KiB floor)")
m5_clean = getv('lr_mtd5_clean_avail_kib')
m5_s2_u, m5_s2_a = getv('lr_mtd5_after_stage2_used_kib'), getv('lr_mtd5_after_stage2_avail_kib')
m5_c_u, m5_c_a = getv('lr_mtd5_after_core_used_kib'), getv('lr_mtd5_after_core_avail_kib')
m5_d_u, m5_d_a = getv('lr_mtd5_with_dongle_used_kib'), getv('lr_mtd5_with_dongle_avail_kib')
print(f"mtd5 store    4736 KiB (0xb50000): clean {m5_clean} KiB -> +stage2 {m5_s2_u}/{m5_s2_a} KiB -> +core {m5_c_u}/{m5_c_a} KiB -> +dongle {m5_d_u}/{m5_d_a} KiB free")
print(f"mtd6 mfg       64 KiB (0xff0000): {mtd6_used:7d} B used, {65536 - mtd6_used:7d} B free (stock ro)")
PY
    echo "RESULT layout_r_all=OK"
}

test_mtd4_migrated() {
    # §5.2 item 10: prove build_migrated_mtd4.py images mount cleanly on Linux
    # 6.18.65 Layout R mtd4 (5,696 KiB), pass POST /flash/data via recovery-api
    # + mtdflash write data, preserve modes/uid/gid/links/specials/xattrs,
    # survive write/modify/delete/sync/remount, measure real df -k >= 1,536 KiB,
    # and boot Layout R /init with overlayfs and zero migrate_data moves.
    local loader="$OUT_DIR/vmlinux-malta-loader"
    local rec_uimg="$OUT_DIR/vmlinux-malta-recovery.uImage"
    local rec_elf="$OUT_DIR/vmlinux-malta-recovery"
    local slim_root="$OUT_DIR/slim-root-extra.sqfs"
    local hub_loader="$OUT_DIR/harmony-hub-loader-layout-r.uImage"
    local stage2_tar="$OUT_DIR/qemu-stage2.tar"
    local core_sqfs="$OUT_DIR/qemu-core.sqfs"
    local core_id_file="$OUT_DIR/qemu-core-pack-id"
    local xattr_chk="$OUT_DIR/qemu-xattr-check"
    local req
    for req in "$loader" "$rec_uimg" "$rec_elf" "$slim_root" "$hub_loader" \
               "$stage2_tar" "$core_sqfs" "$core_id_file" "$xattr_chk" "$SLIM_BUSYBOX" \
               "$OUT_DIR/k6-stage"; do
        [ -s "$req" ] || { echo "mtd4-migrated: missing prerequisite $req" >&2; return 1; }
    done

    local MTD_LR="phram.phram=nor,$FLASH_ADDR,16Mi,64ki mtdparts=nor:64k(u-boot)ro,960k(loader),1728k(recovery),3136k(root),5696k(data),4736k(store),64k(mfg)ro"
    local KARGS_LR="mem=64M console=ttyS1 $MTD_LR rdinit=/init"
    local KARGS_LR_PREP="$MEMORY $MTD_LR"
    local LR_LOADER_QEMU=(qemu-system-mips -M malta -cpu 24Kc -m 256 -display none -monitor none
                          -no-reboot -vga none -kernel "$loader")
    local workdir="$T/mtd4-mig"
    local repo_root="${REPO_ROOT:-$(cd "$HERE/../../.." && pwd)}"
    rm -rf "$workdir" && mkdir -p "$workdir"

    # Build a clean Layout R base flash image (mtd4 erased to 0xFF).
    local base_img="$workdir/lr-base.bin"
    python3 - "$BACKUP" "$hub_loader" "$rec_uimg" "$slim_root" "$base_img" <<'PY'
import os, sys
backup, h_loader, m_rec, slim_root, out_path = sys.argv[1:6]
img = bytearray(b'\xff' * 0x1000000)
slots = [
    (0x000000, 0x010000, os.path.join(backup, 'mtd0.bin')),
    (0x010000, 0x0f0000, h_loader),
    (0x100000, 0x1b0000, m_rec),
    (0x2b0000, 0x310000, slim_root),
    (0xff0000, 0x010000, os.path.join(backup, 'mtd6.bin')),
]
for off, limit, path in slots:
    if not os.path.isfile(path):
        continue
    data = open(path, 'rb').read()
    assert len(data) <= limit
    img[off:off + len(data)] = data
open(out_path, 'wb').write(img)
PY

    # Build fixtures + verify-files.txt manifests via build_migrated_mtd4.py.
    local db_bin="$repo_root/payload/bin/dropbearmulti"
    [ -f "$db_bin" ] || db_bin="$OUT_DIR/dropbearmulti"
    local db_pin="$repo_root/build/pins/dropbearmulti"
    python3 - "$repo_root" "$workdir" "$db_bin" "$db_pin" \
        "${HUB1_BACKUP:-}" "${BACKUP:-}" "${HUB2_K6S1E_BACKUP:-}" <<'PY'
import hashlib, io, json, os, stat, sys, tarfile, tempfile
from pathlib import Path

repo = Path(sys.argv[1])
workdir = Path(sys.argv[2])
db_bin = Path(sys.argv[3])
db_pin = Path(sys.argv[4]) if sys.argv[4] and Path(sys.argv[4]).is_file() else None
b_hub1 = Path(sys.argv[5]) if sys.argv[5] else None
b_hub2s = Path(sys.argv[6]) if sys.argv[6] else None
b_hub2k = Path(sys.argv[7]) if sys.argv[7] else None

sys.path.insert(0, str(repo / "build/kernel6-sprint1/tools"))
sys.path.insert(0, str(repo / "build/kernel6-sprint1/tests"))
import build_migrated_mtd4 as bmm
import test_build_migrated_mtd4 as tb

def emit_manifest(built_path: Path, out_txt: Path, synthetic: bool):
    tree = bmm.parse_jffs2(built_path.read_bytes())
    lines = []
    seen_ino = {}
    for rel, ino, inode in tree.walk():
        if not rel.startswith("upper/"):
            continue
        mode = stat.S_IMODE(inode.mode)
        if stat.S_ISREG(inode.mode):
            sha = hashlib.sha256(inode.data).hexdigest()
            lines.append(f"reg|{rel}|{sha}|{mode:o}:{inode.uid}:{inode.gid}|")
            if ino in seen_ino:
                lines.append(f"hlink|{rel}|{seen_ino[ino]}|||")
            else:
                seen_ino[ino] = rel
        elif stat.S_ISDIR(inode.mode):
            lines.append(f"dir|{rel}|{mode:o}:{inode.uid}:{inode.gid}||")
            if inode.xattrs.get((5, b"overlay.opaque")) == b"y":
                lines.append(f"opaque|{rel}|||")
        elif stat.S_ISLNK(inode.mode):
            tgt = inode.data.decode("utf-8", "surrogateescape")
            lines.append(f"lnk|{rel}|{tgt}|||")
        elif stat.S_ISFIFO(inode.mode):
            lines.append(f"fifo|{rel}|{mode:o}|||")
        elif stat.S_ISSOCK(inode.mode):
            lines.append(f"sock|{rel}|{mode:o}|||")
        elif stat.S_ISCHR(inode.mode):
            maj, mn = inode.rdev
            lines.append(f"chr|{rel}|{mode:o}:{maj:x}:{mn:x}|||")
    if synthetic:
        for absent in ("upper/cache", "upper/data/rootssh", "upper/etc/.wh.hidden",
                       "upper/etc/sub/.wh.__dir_opaque", "upper/data/codex/bin/busybox-extra"):
            lines.append(f"absent|{absent}|||")
    out_txt.write_text("\n".join(lines) + "\n")

fixtures = []

def build_fixture(name: str, bkp_dir: Path, synthetic: bool, allow_unk: bool):
    fdir = workdir / name
    fdir.mkdir(parents=True, exist_ok=True)
    out = fdir / "mtd4.jffs2"
    rep = bmm.build_migrated_mtd4(
        bkp_dir, repo, db_bin, out,
        dropbear_pin_path=db_pin,
        allow_unknown_stock_hashes=allow_unk,
    )
    emit_manifest(out, fdir / "verify-files.txt", synthetic)
    fixtures.append({
        "name": name,
        "synthetic": synthetic,
        "size": rep["size"],
        "estFreeKiB": rep["estimatedFreeKiB"],
        "legacyTvKept": rep["legacyTvKept"],
    })

def inject_converted(mtd4_bytes: bytes, ids: list[str]) -> bytes:
    t = bmm.parse_jffs2(mtd4_bytes)
    has_upper = b"upper" in t.children.get(1, {})
    prefix = "upper/" if has_upper else ""
    for idx, pid in enumerate(ids):
        tb._add_file(t, f"{prefix}data/codex/plugins/registry/{idx}", f"{pid} 1 0\n".encode(), 0o600)
        tb._add_file(t, f"{prefix}data/codex/plugins/slots/{pid}/1/manifest.json", b"{}", 0o644)
    return tb._pack_to_5m(t)

# 1. Synthetic full-feature overlay fixture (always runs)
with tempfile.TemporaryDirectory() as td:
    td = Path(td)
    t = bmm.Jffs2Tree()
    op_ino = t.ensure_dir("upper/etc/opt-opaque")
    t.inodes[op_ino].xattrs[(5, b"overlay.opaque")] = b"y"
    t.inodes[op_ino].xattrs[(5, b"overlay.origin")] = b"stale"
    sub_ino = t.ensure_dir("upper/etc/sub")
    t.inodes[sub_ino].xattrs[(5, b"overlay.origin")] = b"stale"
    tb._add_file(t, "upper/etc/sub/.wh.__dir_opaque", b"", 0o644)
    tb._add_file(t, "upper/etc/.wh.hidden", b"", 0o644)
    tb._add_file(t, "upper/etc/keep.conf", b"ok\n", 0o644)
    tb._add_file(t, "upper/etc/dropbear/dropbear_ed25519_host_key", b"fake-key", 0o600)
    tb._add_file(t, "upper/home/root/.ssh/authorized_keys", b"ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAItest qemu@test\n", 0o600)
    t.inodes[t.get("upper/home/root/.ssh")[0]].mode = stat.S_IFDIR | 0o700
    tb._add_special(t, "upper/dev/log", stat.S_IFSOCK | 0o666)
    tb._add_special(t, "upper/etc/bluetooth/pin_exchange_fifo", stat.S_IFIFO | 0o644)
    s_ino = tb._add_file(t, "upper/data/shared/one", b"same", 0o640, uid=10, gid=20)
    t.link(t.ensure_dir("upper/data/shared"), b"two", s_ino)
    tb._add_file(t, "upper/data/codex/bin/busybox-extra", b"old", 0o755)
    tb._add_file(t, "upper/data/rootssh/bin/dropbearmulti", b"old", 0o755)
    tb._add_file(t, "upper/cache/junk", b"leak", 0o644)
    tb._add_file(t, "upper/data/codex/webos/tvs.tsv", b"192.0.2.10\tk\n", 0o600)
    tb._add_file(t, "upper/data/codex/bin/codex_webos", b"legacy-w", 0o755)
    tb._add_file(t, "upper/data/codex/webos_service.sh", b"#!/bin/sh\n", 0o755)
    bkp = tb._write_step0_backup(td / "syn", tb._pack_to_5m(t),
                                 starting_state="two-slot-6.18", osrelease="6.18.65")
    build_fixture("synthetic-features", bkp, True, True)

# 2. Real backups when present
if b_hub1 and (b_hub1 / "mtd4.bin").is_file():
    with tempfile.TemporaryDirectory() as td:
        td = Path(td)
        bkp = tb._backup_wrapper(td, b_hub1, "h1-off", "stock-2.6.31", "2.6.31-g89d565c")
        build_fixture("hub1-offline", bkp, False, False)
        conv = inject_converted((b_hub1 / "mtd4.bin").read_bytes(),
                                ["com.melodious.webos", "com.melodious.androidtv"])
        bkp_c = tb._write_step0_backup(td / "h1-conv", conv,
                                       starting_state="stock-2.6.31", osrelease="2.6.31-g89d565c",
                                       real_dir=b_hub1)
        build_fixture("hub1-converted", bkp_c, False, False)

if b_hub2s and (b_hub2s / "mtd4.bin").is_file():
    with tempfile.TemporaryDirectory() as td:
        td = Path(td)
        bkp = tb._backup_wrapper(td, b_hub2s, "h2-stock", "stock-2.6.31", "2.6.31-g89d565c")
        build_fixture("hub2-stock", bkp, False, False)

if b_hub2k and (b_hub2k / "mtd4.bin").is_file():
    with tempfile.TemporaryDirectory() as td:
        td = Path(td)
        bkp = tb._backup_wrapper(td, b_hub2k, "h2k-off", "two-slot-6.18", "6.18.65")
        build_fixture("hub2-k6s1e-offline", bkp, False, True)
        conv = inject_converted((b_hub2k / "mtd4.bin").read_bytes(), ["com.melodious.androidtv"])
        bkp_c = tb._write_step0_backup(td / "h2k-conv", conv,
                                       starting_state="two-slot-6.18", osrelease="6.18.65",
                                       real_dir=b_hub2k)
        build_fixture("hub2-k6s1e-converted", bkp_c, False, True)

(workdir / "fixtures.json").write_text(json.dumps(fixtures, indent=2) + "\n")
print(f"RESULT mtd4_mig_built_count={len(fixtures)}")
PY

    run_mig_fixture() { # $1 name, $2 in_flash, $3 write_raw (0|1), $4 synthetic (0|1)
        local name="$1" in_flash="$2" write_raw="$3" is_syn="$4"
        local fdir="$workdir/$name" stage="$workdir/stage-$name" cpio="$workdir/stage-$name.cpio"
        local log="$R/mtd4-mig-$name.log"
        initramfs "$stage" "$HERE/mtd4_migrated_fixture.sh" "$cpio" \
            sh mount umount mkdir rm cp cat grep awk df sync sleep ls stat sha256sum readlink dd tr ln
        mkdir -p "$stage/fixture"
        printf '%s\n' "$name" > "$stage/fixture/label"
        printf '%s\n' 1536 > "$stage/fixture/floor-kib"
        printf '%s\n' "$write_raw" > "$stage/fixture/write-raw"
        printf '%s\n' "$is_syn" > "$stage/fixture/check-synthetic"
        cp "$xattr_chk" "$stage/fixture/xattr-check"
        cp "$fdir/verify-files.txt" "$stage/fixture/verify-files.txt"
        [ "$write_raw" = "1" ] && cp "$fdir/mtd4.jffs2" "$stage/fixture/mtd4.jffs2"
        (cd "$stage" && find . | cpio -o -H newc --quiet) > "$cpio"
        python3 "$HERE/qemu_run.py" --log "$log" --seconds 120 \
            --finish-on "RESULT mtd4_migrated_fixture=OK" -- \
            "${QEMU[@]}" -serial null -serial stdio -initrd "$cpio" \
            -device loader,file="$in_flash",addr=$FLASH_ADDR,force-raw=on -append "$KARGS_LR_PREP"
        guest_result mtd4_migrated_fixture "$log"
        guest_result "mtd4_mig_${name}_layout" "$log"
        guest_result "mtd4_mig_${name}_verify" "$log"
        guest_result "mtd4_mig_${name}_rw_remount" "$log"
        guest_result "mtd4_mig_${name}_floor" "$log"
    }

    # Prove POST /flash/data in real Malta recovery on synthetic-features (truncated 64 KiB-aligned).
    local syn_jffs2="$workdir/synthetic-features/mtd4.jffs2"
    local syn_flashed="$workdir/syn-after-http.bin"
    rm -f "$syn_flashed"
    python3 "$HERE/qemu_run.py" --log "$R/mtd4-mig-http-flash.log" --seconds 90 \
        --expect "recovery ready" \
        --exec-on-expect "python3 - '$syn_jffs2' <<'PYEOF' | tee '$R/mtd4-mig-http-client.log'
import hashlib, http.client, json, sys, time
data = open(sys.argv[1], 'rb').read()
sha = hashlib.sha256(data).hexdigest()
for i in range(15):
    try:
        c = http.client.HTTPConnection('127.0.0.1', 18090, timeout=60)
        c.request('POST', '/flash/data', body=data, headers={'Content-Length': str(len(data)), 'X-Sha256': sha})
        r = c.getresponse()
        body = r.read().decode('utf-8', 'replace')
        c.close()
        assert r.status == 200, (r.status, body)
        d = json.loads(body)
        assert d.get('ok') is True and d.get('partition') == 'data' and d.get('sha256') == sha, d
        print('RESULT mtd4_mig_http_flash_data=OK')
        sys.exit(0)
    except AssertionError:
        raise
    except Exception:
        if i == 14: raise
        time.sleep(1)
PYEOF" \
        --pmemsave "$FLASH_ADDR:0x1000000:$syn_flashed" -- \
        "${LR_LOADER_QEMU[@]}" -netdev user,id=n0,net=192.168.76.0/24,host=192.168.76.2,hostfwd=tcp:127.0.0.1:18090-192.168.76.1:80 \
        -device pcnet,netdev=n0,romfile= -serial null -serial stdio \
        -device loader,file="$base_img",addr=$FLASH_ADDR,force-raw=on -append "$KARGS_LR"
    guest_result mtd4_mig_http_flash_data "$R/mtd4-mig-http-client.log"
    python3 - "$syn_jffs2" "$syn_flashed" <<'PYEOF'
import sys
want = open(sys.argv[1], 'rb').read()
want_padded = want + b'\xff' * (0x590000 - len(want))
got = open(sys.argv[2], 'rb').read()[0x5c0000:0x5c0000 + 0x590000]
assert got == want_padded, 'POST /flash/data flash bytes do not match 0xFF-padded image'
print('RESULT mtd4_mig_http_flash_exact=OK')
PYEOF

    # Run mtd4_migrated_fixture.sh on every built fixture.
    local names
    names=$(python3 -c "import json; print(' '.join(f['name'] for f in json.load(open('$workdir/fixtures.json'))))")
    local name
    for name in $names; do
        if [ "$name" = "synthetic-features" ]; then
            run_mig_fixture "$name" "$syn_flashed" 0 1
        else
            run_mig_fixture "$name" "$base_img" 1 0
        fi
    done

    # Boot real Layout R /init on flashed synthetic-features (with stage-2 + core on mtd5)
    # to prove overlayfs mounts cleanly with zero migrate_data moves and legacy TV predicate works.
    local boot_prep_in="$syn_flashed" boot_staged="$workdir/syn-staged.bin"
    local stage="$workdir/stage-mtd5" cpio="$workdir/stage-mtd5.cpio"
    initramfs "$stage" "$HERE/mtd4_migrated_fixture.sh" "$cpio" \
        sh mount umount mkdir rm cp cat grep awk df sync sleep ls ln realpath mktemp flock rmdir mv wc sed printf dd sha256sum tar chmod
    cat > "$stage/init.real" <<'EOF'
#!/bin/sh
set -eu
mount -t proc proc /proc
mount -t sysfs sysfs /sys
mount -t devtmpfs dev /dev
mkdir -p /fixture/stage2 /fixture/packs
packid=$(cat /fixture/expected-pack-id)
for b in /fixture/stage2-in/*; do
    /fixture/k6-stage /fixture/stage-stage2.sh "$b"
done
PACK_NAME=core PACK_EXPECT="$packid" /fixture/k6-stage /fixture/stage-pack.sh /fixture/packs-in/core.sqfs
sync
echo "RESULT mtd4_mig_stage_mtd5=OK"
while :; do sleep 60; done
EOF
    chmod 755 "$stage/init.real"
    mkdir -p "$stage/fixture/stage2-in" "$stage/fixture/packs-in"
    cp "$OUT_DIR/k6-stage" "$HERE/../tools/stage-stage2.sh" "$HERE/../tools/stage-pack.sh" "$stage/fixture/"
    cp "$core_sqfs" "$stage/fixture/packs-in/core.sqfs"
    cp "$core_id_file" "$stage/fixture/expected-pack-id"
    tar -C "$stage/fixture/stage2-in" -xf "$stage2_tar"
    (cd "$stage" && find . | cpio -o -H newc --quiet) > "$cpio"
    rm -f "$boot_staged"
    python3 "$HERE/qemu_run.py" --log "$R/mtd4-mig-stage-mtd5.log" --seconds 120 \
        --finish-on "RESULT mtd4_mig_stage_mtd5=OK" --pmemsave "$FLASH_ADDR:0x1000000:$boot_staged" -- \
        "${QEMU[@]}" -serial null -serial stdio -initrd "$cpio" \
        -device loader,file="$boot_prep_in",addr=$FLASH_ADDR,force-raw=on -append "$KARGS_LR_PREP"
    guest_result mtd4_mig_stage_mtd5 "$R/mtd4-mig-stage-mtd5.log"

    python3 "$HERE/qemu_run.py" --log "$R/mtd4-mig-normal-boot.log" --seconds 120 \
        --expect "handing over to stock /sbin/init" --finish-on "RESULT mtd4_mig_overlay_boot=OK" \
        --send '+20:\r' \
        --send '+22:grep -q "upperdir=/data/upper" /proc/mounts && echo RESULT m_ov=O""K\r' \
        --send '+25:sh /data/codex/bundled_plugins.sh legacy com.melodious.webos && echo RESULT m_lw=O""K\r' \
        --send '+28:sh /data/codex/bundled_plugins.sh legacy com.melodious.androidtv || echo RESULT m_la=O""K\r' \
        --send '+31:echo RESULT mtd4_mig_overlay_boot=O""K\r' -- \
        "${LR_LOADER_QEMU[@]}" -nic none -serial null -serial stdio \
        -device loader,file="$boot_staged",addr=$FLASH_ADDR,force-raw=on -append "$KARGS_LR"
    guest_result m_ov "$R/mtd4-mig-normal-boot.log"
    guest_result m_lw "$R/mtd4-mig-normal-boot.log"
    guest_result m_la "$R/mtd4-mig-normal-boot.log"
    guest_result mtd4_mig_overlay_boot "$R/mtd4-mig-normal-boot.log"
    ! grep -aE 'moved [0-9]+ top-level|data migration complete|upper whiteout translation complete' "$R/mtd4-mig-normal-boot.log"
    ! grep -aiE 'jffs2:.*(err|warn|crc|argh|oops|magic|corrupt|fail|bad|invalid)' "$R/mtd4-mig-normal-boot.log"

    # Print summary separating measured df -k free space from derived estimates.
    python3 - "$workdir/fixtures.json" "$R" <<'PY'
import json, re, sys
from pathlib import Path
fixtures = json.load(open(sys.argv[1]))
rdir = Path(sys.argv[2])
print("=== mtd4-migrated summary (measured df -k vs derived estimate) ===")
for f in fixtures:
    name = f["name"]
    log = (rdir / f"mtd4-mig-{name}.log").read_text(errors="replace")
    m = re.search(rf"^RESULT mtd4_mig_{re.escape(name)}_avail_kib=(\d+)", log, re.M)
    pm = re.search(rf"^RESULT mtd4_mig_{re.escape(name)}_post_avail_kib=(\d+)", log, re.M)
    avail = int(m.group(1)) if m else -1
    pavail = int(pm.group(1)) if pm else -1
    print(f"{name:22s} img={f['size']:7d} B  derived_est_free={f['estFreeKiB']:4d} KiB  measured_df_free={avail:4d} KiB  post_rw_free={pavail:4d} KiB  legacyTv={f['legacyTvKept']}")
PY
    echo "RESULT mtd4_migrated_all=OK"
}

test_ula() {
    # Matter step 1b (BUILD_MATTER_1B_ULA_AND_CHECKS_PROMPT, D13/D18; PR #533
    # adds the Thread RIO case): two Malta guests cabled together on a socket
    # LAN. The peer (ula_peer_init.sh + ra_sender.c) advertises a ULA prefix
    # and a global prefix side by side by router advertisement, plus a Route
    # Information Option for an off-link ULA prefix (fd11:22::/64) through
    # itself; the hub (ula_hub_check.sh) runs the real
    # offline_egress_guard.sh on a 2 s tick and proves the ULA prefix is
    # accepted and its host reachable, the RIO route is installed and its
    # off-link host reachable over guard ticks, no IPv6 default route ever
    # appears (accept_ra_defrtr=0, sampled continuously), the global prefix
    # is never used and its host unreachable, link-local still works, and
    # the IPv4 guard is unchanged.
    local repo_root guard_src cross_gcc stage
    repo_root="$(cd "$HERE/../../.." && pwd)"
    [ -s "$KERNEL" ] || { echo "ula: $KERNEL missing (run build.sh malta first)" >&2; return 1; }
    [ -s "$SLIM_BUSYBOX" ] || { echo "ula: $SLIM_BUSYBOX missing (build the complete BusyBox 1.37)" >&2; return 1; }
    [ -s "$OUT_DIR/qemu-test-modules/load.list" ] || { echo "ula: $OUT_DIR/qemu-test-modules missing (run build.sh malta first)" >&2; return 1; }
    guard_src="$OUT_DIR/offline_egress_guard.sh"
    [ -f "$guard_src" ] || guard_src="$repo_root/payload/scripts/offline_egress_guard.sh"
    [ -f "$guard_src" ] || { echo "ula: product script $guard_src missing (run via docker.sh, which stages it into out/)" >&2; return 1; }
    cross_gcc="$(command -v mips-linux-gnu-gcc || command -v mips-linux-gnu-gcc-13 || true)"
    [ -n "$cross_gcc" ] || { echo "ula: MIPS cross compiler missing (run via docker.sh)" >&2; return 1; }
    "$cross_gcc" -O2 -static -o "$T/ra_sender" "$HERE/ra_sender.c" || return 1

    # One multicast socket segment for both guests. Multicast (ND, RA)
    # crosses it as on a real LAN; broadcast ARP observably does not (see
    # ula_hub_check.sh), so IPv4 there is asserted at routing level.
    # Distinct MACs: the QEMU default would give both guests the same
    # one, breaking DAD and neighbour resolution.
    local qemu_peer=("${QEMU[@]}" -m 64 -device pcnet,netdev=n0,romfile=,mac=52:54:00:12:34:57 \
        -netdev socket,id=n0,mcast=230.0.0.1:18777)
    local qemu_hub=("${QEMU[@]}" -m 64 -device pcnet,netdev=n0,romfile=,mac=52:54:00:12:34:56 \
        -netdev socket,id=n0,mcast=230.0.0.1:18777)

    # Peer guest: static addresses + the RA sender.
    stage="$T/ula-peer-stage"
    initramfs "$stage" "$HERE/ula_peer_init.sh" "$T/ula-peer.cpio" \
        sh mount mkdir cat sleep ip ifconfig grep ls insmod sync poweroff
    mkdir -p "$stage/fixture/modules"
    cp "$OUT_DIR/qemu-test-modules/load.list" "$stage/fixture/modules/"
    while read -r _m; do cp "$OUT_DIR/qemu-test-modules/$_m" "$stage/fixture/modules/"; done < "$OUT_DIR/qemu-test-modules/load.list"
    cp "$T/ra_sender" "$stage/fixture/ra_sender" && chmod 755 "$stage/fixture/ra_sender"
    (cd "$stage" && find . | cpio -o -H newc --quiet) > "$T/ula-peer.cpio"

    # Hub guest: the real guard, ticked in the background.
    stage="$T/ula-hub-stage"
    initramfs "$stage" "$HERE/ula_hub_check.sh" "$T/ula-hub.cpio" \
        sh mount mkdir cat sleep usleep ip ping6 ping ifconfig route grep ls sed awk \
        wc tr date cp chmod rm insmod sync poweroff
    mkdir -p "$stage/fixture/modules"
    cp "$OUT_DIR/qemu-test-modules/load.list" "$stage/fixture/modules/"
    while read -r _m; do cp "$OUT_DIR/qemu-test-modules/$_m" "$stage/fixture/modules/"; done < "$OUT_DIR/qemu-test-modules/load.list"
    cp "$guard_src" "$stage/fixture/offline_egress_guard.sh" && chmod 755 "$stage/fixture/offline_egress_guard.sh"
    (cd "$stage" && find . | cpio -o -H newc --quiet) > "$T/ula-hub.cpio"

    # Peer first (it advertises from boot); the hub is the guest under test.
    # --finish-on the full "=OK" (as ble/wifi3 do): a bare "RESULT ula_done="
    # prefix matches mid-line over the serial stream, qemu_run.py then kills
    # QEMU and inserts its own newline, splitting the verdict line and failing
    # a passing gate. On FAIL the guest still powers off, ending the run.
    python3 "$HERE/qemu_run.py" --log "$R/ula-peer.log" --seconds 300 -- \
        "${qemu_peer[@]}" -serial null -serial stdio -initrd "$T/ula-peer.cpio" \
        -append "console=ttyS1 rdinit=/init" &
    local peer_pid=$!
    local log="$R/ula-hub.log"
    python3 "$HERE/qemu_run.py" --log "$log" --seconds 300 --finish-on "RESULT ula_done=OK" -- \
        "${qemu_hub[@]}" -serial null -serial stdio -initrd "$T/ula-hub.cpio" \
        -append "console=ttyS1 rdinit=/init" || true
    kill "$peer_pid" 2>/dev/null || true
    wait "$peer_pid" 2>/dev/null || true
    grep -a '^RESULT' "$log" || true
    guest_result ula_done "$log" || return 1
    grep -aq "=FAIL" "$log" && { echo "ula: FAIL results in $log" >&2; return 1; }
    grep -aq "Kernel panic" "$log" && { echo "ula: kernel panic in $log" >&2; return 1; }
    grep -aq "Kernel panic" "$R/ula-peer.log" && { echo "ula: kernel panic in peer log" >&2; return 1; }
    echo 'RESULT ula_all=OK'
}

test_matter() {
    # Matter step 1 (BUILD_MATTER_1_KERNEL_USB_PLUMBING_PROMPT): kernel IPv6 and
    # swap, the IPv6 egress guard, and the USB pack/swap plumbing. The guest
    # init (matter_check.sh) runs the whole sequence on a 64 MiB Malta with a
    # pcnet32 NIC and a USB flash image (ext4 data partition + swap partition).
    local repo_root matter_src guard_src usbport_src disk log mode stage initrd
    local cross_gcc
    repo_root="$(cd "$HERE/../../.." && pwd)"
    [ -s "$KERNEL" ] || { echo "matter: $KERNEL missing (run build.sh malta first)" >&2; return 1; }
    [ -s "$SLIM_BUSYBOX" ] || { echo "matter: $SLIM_BUSYBOX missing (build the complete BusyBox 1.37)" >&2; return 1; }
    [ -d "$OUT_DIR/qemu-test-modules" ] || { echo "matter: $OUT_DIR/qemu-test-modules missing (run build.sh malta first)" >&2; return 1; }
    [ -s "$OUT_DIR/qemu-test-modules/load.list" ] || { echo "matter: qemu-test-modules has no load.list" >&2; return 1; }
    matter_src="$OUT_DIR/matter_usb.sh"
    [ -f "$matter_src" ] || matter_src="$repo_root/payload/scripts/matter_usb.sh"
    guard_src="$OUT_DIR/offline_egress_guard.sh"
    [ -f "$guard_src" ] || guard_src="$repo_root/payload/scripts/offline_egress_guard.sh"
    usbport_src="$OUT_DIR/usb_port_service.sh"
    [ -f "$usbport_src" ] || usbport_src="$repo_root/payload/scripts/usb_port_service.sh"
    for f in "$matter_src" "$guard_src" "$usbport_src"; do
        [ -f "$f" ] || { echo "matter: product script $f missing (run via docker.sh, which stages it into out/)" >&2; return 1; }
    done
    command -v mksquashfs > /dev/null || { echo "matter: mksquashfs missing (run via docker.sh)" >&2; return 1; }
    command -v mkfs.ext4 > /dev/null || { echo "matter: mkfs.ext4 missing (run via docker.sh)" >&2; return 1; }
    command -v mkswap > /dev/null || { echo "matter: mkswap missing (run via docker.sh)" >&2; return 1; }
    command -v sfdisk > /dev/null || { echo "matter: sfdisk missing (run via docker.sh)" >&2; return 1; }
    cross_gcc="$(command -v mips-linux-gnu-gcc || command -v mips-linux-gnu-gcc-13 || true)"
    [ -n "$cross_gcc" ] || { echo "matter: MIPS cross compiler missing (run via docker.sh)" >&2; return 1; }

    # The verified pack: a placeholder payload at the pack root.
    rm -rf "$T/matter-pack-root" "$T/matter-usb-root" && mkdir -p "$T/matter-pack-root" "$T/matter-usb-root/matter"
    { echo "matter step 1 placeholder bridge (step 2 installs the real one)"; \
      for i in $(seq 1 2000); do echo "pack padding line $i"; done; } > "$T/matter-pack-root/matter-bridge"
    mksquashfs "$T/matter-pack-root" "$T/matter-bridge.sqfs" -b 128K -comp xz -noappend \
        -all-root -no-xattrs -no-exports -processors 1 > "$T/matter-mksquashfs.log" 2>&1 ||
        { tail -n 10 "$T/matter-mksquashfs.log" >&2; return 1; }
    cp "$T/matter-bridge.sqfs" "$T/matter-usb-root/matter/matter-bridge.sqfs"
    printf '#!/bin/sh\necho probe-ran\n' > "$T/matter-usb-root/matter/probe.sh" && chmod 755 "$T/matter-usb-root/matter/probe.sh"
    local pack_sha
    pack_sha="$(sha256sum "$T/matter-bridge.sqfs" | cut -d ' ' -f1)"

    # USB flash image: partition 1 ext4 (data + pack), partition 2 swap.
    disk="$T/matter-usb.img"
    rm -f "$disk" "$T/matter-data.img" "$T/matter-swap.img"
    truncate -s 64M "$T/matter-data.img" "$T/matter-swap.img" && truncate -s 129M "$disk"
    mkfs.ext4 -q -F -d "$T/matter-usb-root" "$T/matter-data.img" || return 1
    mkswap "$T/matter-swap.img" > /dev/null || return 1
    printf 'label: dos\nstart=2048, size=131072, type=83\nstart=133120, size=131072, type=82\n' | sfdisk "$disk" || return 1
    dd if="$T/matter-data.img" of="$disk" bs=512 seek=2048 conv=notrunc 2>/dev/null || return 1
    dd if="$T/matter-swap.img" of="$disk" bs=512 seek=133120 conv=notrunc 2>/dev/null || return 1

    "$cross_gcc" -O2 -static -o "$T/memhog" "$HERE/memhog.c" || return 1

    for mode in full missing-drive; do
        stage="$T/matter-stage-$mode"
        initramfs "$stage" "$HERE/matter_check.sh" "$T/matter-$mode.cpio" \
            sh mount umount mkdir cat chmod sleep insmod ifconfig grep killall rm cp mv ln sync \
            poweroff ip route sed awk wc dd mknod date ls stat df tr cut head tail dmesg \
            mkswap swapon swapoff blkid sha256sum setsid ping \
            uname ps pidof readlink expr basename dirname hostname free
        mkdir -p "$stage/fixture/modules"
        cp "$OUT_DIR/qemu-test-modules/load.list" "$stage/fixture/modules/"
        while read -r _m; do cp "$OUT_DIR/qemu-test-modules/$_m" "$stage/fixture/modules/"; done < "$OUT_DIR/qemu-test-modules/load.list"
        cp "$matter_src" "$stage/fixture/matter_usb.sh"
        cp "$guard_src" "$stage/fixture/offline_egress_guard.sh"
        cp "$usbport_src" "$stage/fixture/usb_port_service.sh"
        cp "$T/memhog" "$stage/fixture/memhog"
        cp "$T/matter-bridge.sqfs" "$stage/fixture/good.sqfs"
        printf '%s %s\n' "$pack_sha" "matter-bridge.sqfs" > "$stage/fixture/expected.sha256"
        printf '%s\n' "$mode" > "$stage/fixture/mode"
        chmod 755 "$stage/fixture/memhog" \
            "$stage/fixture/matter_usb.sh" "$stage/fixture/offline_egress_guard.sh" "$stage/fixture/usb_port_service.sh"
        (cd "$stage" && find . | cpio -o -H newc --quiet) > "$T/matter-$mode.cpio"
    done

    # romfile= empty: the container's QEMU has no efi-pcnet.rom option ROM, and
    # the guest never boots from the NIC.
    local qemu_matter=("${QEMU[@]}" -m 64 -device pcnet,netdev=n0,romfile= -netdev user,id=n0)
    log="$R/matter-full.log"
    python3 "$HERE/qemu_run.py" --log "$log" --seconds 900 --finish-on "RESULT matter_done=OK" -- \
        "${qemu_matter[@]}" -serial null -serial stdio -initrd "$T/matter-full.cpio" \
        -append "console=ttyS1 rdinit=/init" \
        -drive file="$disk",format=raw,if=none,id=usbdisk \
        -device usb-storage,drive=usbdisk,id=usbdisk0
    grep -a '^RESULT' "$log" || true
    guest_result matter_done "$log" || return 1
    grep -aq "=FAIL" "$log" && { echo "matter: FAIL results in $log" >&2; return 1; }
    grep -aq "Kernel panic" "$log" && { echo "matter: kernel panic in $log" >&2; return 1; }

    log="$R/matter-missing-drive.log"
    python3 "$HERE/qemu_run.py" --log "$log" --seconds 600 --finish-on "RESULT matter_done=OK" -- \
        "${qemu_matter[@]}" -serial null -serial stdio -initrd "$T/matter-missing-drive.cpio" \
        -append "console=ttyS1 rdinit=/init"
    grep -a '^RESULT' "$log" || true
    guest_result matter_done "$log" || return 1
    grep -aq "=FAIL" "$log" && { echo "matter: FAIL results in $log" >&2; return 1; }
    echo 'RESULT matter_all=OK'
}

case "${1:-all}" in
    ble) test_ble ;;
    matter) test_matter ;;
    ula) test_ula ;;
    hal) test_hal ;;
    night) test_night ;;
    mtd-rw) test_mtd_rw ;;
    fs) test_fs ;;
    boot|rw) test_rw ;;
    recovery) test_recovery ;;
    migration) test_migration ;;
    recovery-ap) test_recovery_ap ;;
    store) test_store ;;
    capacity) test_capacity ;;
    wifi3) test_wifi3 ;;
    wifi5g) test_wifi5g ;;
    oneslot) test_oneslot ;;
    stage-recovery) test_stage_recovery ;;
    factoryreset) test_factoryreset ;;
    pack) test_pack ;;
    budget) test_budget ;;
    layout-r) test_layout_r ;;
    mtd4-migrated) test_mtd4_migrated ;;
    all) test_fs; test_rw ;;
    *) echo "usage: $0 fs|boot|rw|mtd-rw|hal|night|ble|matter|ula|recovery|migration|recovery-ap|store|capacity|wifi3|wifi5g|oneslot|stage-recovery|factoryreset|pack|budget|layout-r|mtd4-migrated|all" >&2; exit 1 ;;
esac
