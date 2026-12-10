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
#   qemu_test.sh wifi5g   two-radio 5 GHz USB Wi-Fi proof (mac80211_hwsim radios=3: AP,
#                         built-in, dongle): dongle-absent timeout, promotion to ath0,
#                         unplug fallback guard, recovery AP on ath9 (wifi5g_check.sh)
#   qemu_test.sh mtd-rw   tools/mtd-rw on read-only partitions: refusal, mtd5 only, stage, re-verify
#   qemu_test.sh night    night mode for the front light (#279): the Hub's harmony_pimento.c on
#                         malta against a stand-in GPIO chip; the filter truth table, the
#                         "Find my hub" bypass, restore on off, and the saved setting across
#                         reboots (applied by the real /init from /data/codex/night_mode.conf)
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
BUSYBOX="$OUT_DIR/busybox-mips-static"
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

initramfs() {  # $1 staging dir, $2 init script, $3 output cpio, applets...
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
    local fixture="$T/recovery-fixture" base="$T/recovery-base.bin"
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
    initramfs "$fixture" "$HERE/recovery_fixture.sh" "$T/recovery-prep.cpio" \
        sh mount umount mv rm ln cp mkdir cat grep sync sleep
    mkdir -p "$fixture/fixture"
    cp "$db" "$fixture/fixture/dropbearmulti"
    (cd "$fixture" && find . | cpio -o -H newc --quiet) > "$T/recovery-prep.cpio"
    rm -f "$data" "$after"
    python3 "$HERE/qemu_run.py" --log "$R/recovery-prep.log" --seconds "$secs" \
        --expect "RESULT recovery_fixture=OK" --pmemsave "$FLASH_ADDR:0x1000000:$data" -- \
        "${QEMU[@]}" -serial null -serial stdio -initrd "$T/recovery-prep.cpio" \
        -device loader,file="$base",addr=$FLASH_ADDR,force-raw=on -append "$rw"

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
    local checks='test "$(cat /data/resources/MapList.json)" = "flat map" && test -L /data/resources/dangling && test -d /data/resources/empty'
    local mixed='test "$(cat /data/resources/MapList.json)" = "upper map" && test "$(cat /data/resources/unique)" = "flat-only sibling" && test "$(cat /data/resources/keep)" = "upper-only sibling"'
    local mode
    flash_image "$base"
    cache_fixture migration-cache "$base" "$prepared" credentials "$OUT_DIR/qemu-modules.tar"
    mkdir -p "$T/migration-tests/fixture"
    cp "$HERE/migration_check.sh" "$T/migration-tests/fixture/migration.sh"
    recovery_initrd "$T/migration-tests" "$T/migration-recovery.cpio"

    for mode in ${MIGRATION_MODES:-clean mixed collision floor cut}; do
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
            floor)
                migration_fixture floor "$prepared" "$fixture" "${MIGRATION_LOW_KIB:-124}"
                migration_recovery_boot floor "$fixture"
                migration_fixture floor "$prepared" "$fixture" "${MIGRATION_FIT_KIB:-136}"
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
    local check='cp /data/codex/recovery_ap.sh /tmp/recovery_ap.sh && sh /tmp/recovery_ap.sh start; sleep 10; /usr/sbin/wpa_cli -p /var/run/codex_wpa_ap -i ath0 status; ifconfig ath0; pidof codex_dhcpd; pidof codex_portal; cat /cache/codex-recovery.log; /data/codex/bin/busybox-extra wget -q -O - http://192.168.76.1/ | grep -q "Harmony" && /usr/sbin/wpa_cli -p /var/run/codex_wpa_ap -i ath0 status | grep -q "^mode=AP" && ifconfig ath0 | grep -q "inet addr:192.168.76.1" && pidof codex_dhcpd >/dev/null && pidof codex_portal >/dev/null && echo RESULT recovery_ap_runtime=O""K'
    flash_image "$base"
    cache_fixture recovery-ap-cache "$base" "$prepared" credentials "$OUT_DIR/qemu-modules.tar"
    initramfs "$fixture" "$HERE/migration_fixture.sh" "$initrd" \
        sh mount umount mkdir rmdir mv cp cat ln chmod df awk dd sync sleep
    mkdir -p "$fixture/fixture"
    printf '%s\n' mixed > "$fixture/fixture/migration-mode"
    printf '%s\n' 0 > "$fixture/fixture/migration-free-kib"
    script_path="${RECOVERY_AP_SCRIPT:-$HERE/../../payload/scripts/recovery_ap.sh}"
    cp "$script_path" "$fixture/fixture/recovery_ap.sh"
    cp "$(dirname "$script_path")/../bin/codex_dhcpd" "$(dirname "$script_path")/../bin/codex_portal" "$(dirname "$script_path")/../bin/busybox-extra" "$fixture/fixture/"
    # migration_fixture only stages data; insert the script copy before its
    # final sleep loop, or it would never run.
    python3 - "$fixture/init" <<'EOF'
import sys
path = sys.argv[1]
text = open(path).read()
insert = ("mkdir -p /mnt/data/upper/data/codex/bin\n"
          "cp /fixture/recovery_ap.sh /mnt/data/upper/data/codex/recovery_ap.sh\n"
          "cp /fixture/codex_dhcpd /fixture/codex_portal /fixture/busybox-extra /mnt/data/upper/data/codex/bin/\n"
          "chmod 755 /mnt/data/upper/data/codex/recovery_ap.sh /mnt/data/upper/data/codex/bin/codex_dhcpd /mnt/data/upper/data/codex/bin/codex_portal /mnt/data/upper/data/codex/bin/busybox-extra\n")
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
    for mode in damage mismatch missing; do
        flash="$T/store-$mode.bin"
        cache_fixture "store-make-$mode" "$two" "$flash" "$mode"
        log="$R/store-$mode.log"
        python3 "$HERE/qemu_run.py" --log "$log" --seconds "$secs" \
            --expect "recovery root ready" --send '+1:\r' \
            --send '+3:/bin/sh /fixture/check.sh cache\r' -- \
            "${QEMU[@]}" -serial null -serial stdio -initrd "$T/cache-tests.cpio" \
            -device loader,file="$flash",addr=$FLASH_ADDR,force-raw=on -append "$MEMORY $MTD_BOTH_RW"
        grep -aF "refused module store: missing, damaged or mismatched set $id" "$log"
        grep -aF 'using embedded Wi-Fi recovery' "$log"
        grep -aE "embedded recovery: ($rescue_modules) of \1 modules loaded from /rescue" "$log"
        ! grep -aq 'module .* failed' "$log" || return 1
        ! grep -aq 'verified on mtd5\|handing over to stock' "$log" || return 1
        for result in no_data_layer rescue_modules recovery_wifi recovery_dhcp recovery_ssh; do
            guest_result "$result" "$log"
        done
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
        cp "$OUT_DIR/k6-stage" "$OUT_DIR/k6-insmod" "$HERE/../tools/stage-module-set.sh" "$fixture/fixture/"
        cp "$m/mtd-rw-malta.ko" "$fixture/fixture/mtd-rw.ko"
        cp "$m/mtd-rw-malta-corrupt.ko" "$fixture/fixture/mtd-rw-corrupt.ko"
        # Hub 2's busybox-extra (payload/bin/busybox-extra, copied to out/ by the caller)
        cp "$OUT_DIR/hub-busybox-extra" "$fixture/fixture/busybox-extra"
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
    initramfs "$fixture" "$HERE/wifi3_check.sh" "$initrd" \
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
        guest_result "$result" "$R/wifi3.log" || return 1
    done
    guest_result recovery "$R/wifi3.log" || grep -aq '^RESULT wifi3_recovery=SKIP$' "$R/wifi3.log" || return 1
    grep -aE '^(RESULT wifi3_|CASE )' "$R/wifi3.log"
}

test_wifi5g() {  # Two-radio proof for the 5 GHz USB Wi-Fi userspace
    # (docs/USB_5GHZ_WIFI.md): the product usb_port_service.sh promotion and
    # fallback guard plus recovery_ap.sh, on three hwsim radios (AP, built-in,
    # dongle). No kernel change: radios=3 is a module parameter of the
    # mac80211_hwsim module already in the rescue set.
    local fixture="$T/wifi5g-fixture" initrd="$T/wifi5g.cpio"
    [ -x "$OUT_DIR/qemu-wpa-ap" ] && [ -x "$OUT_DIR/qemu-wpa-cli" ] || { echo "Run build.sh qemu-ap first (needs $OUT_DIR/qemu-wpa-ap and qemu-wpa-cli)" >&2; return 1; }
    initramfs "$fixture" "$HERE/wifi5g_check.sh" "$initrd" \
        sh mount mkdir cat chmod sleep insmod ifconfig grep killall udhcpc udhcpd rm seq poweroff ip pidof date wc tr cut awk sed brctl iwconfig cp mv ln sync true dirname basename readlink expr
    mkdir -p "$fixture/fixture"
    cp "$OUT_DIR/qemu-wpa-ap" "$fixture/fixture/wpa_supplicant"
    cp "$OUT_DIR/qemu-wpa-cli" "$fixture/fixture/wpa_cli"
    cp "$HERE/../../../payload/scripts/usb_port_service.sh" "$HERE/../../../payload/scripts/recovery_ap.sh" "$fixture/fixture/"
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
    all) test_fs; test_rw ;;
    *) echo "usage: $0 fs|boot|rw|night|recovery|migration|recovery-ap|store|capacity|wifi3|wifi5g|all" >&2; exit 1 ;;
esac
