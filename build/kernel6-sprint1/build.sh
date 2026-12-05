#!/bin/bash
# Sprint1b build recipe: Linux 6.18.65 for Hub 2's stock "kernel" slot (mtd1 ONLY), booting the
# stock root file system (mtd3, squashfs 4.0 LZMA) unchanged. Linux host only: run it through
# docker.sh (pinned Ubuntu 24.04 image, Dockerfile) or on an ubuntu-latest CI runner.
#
#   build.sh hub      harmony-hub-k6s1b.uImage (+ .config, System.map, DTB, config-diff.txt)
#   build.sh malta    vmlinux-malta: QEMU malta big-endian kernel, same source/patches/fs options,
#                     for the off-hub file system and boot-path tests (qemu/qemu_test.sh)
#   build.sh busybox  static MIPS BusyBox for the QEMU test initramfs
#   build.sh all      all three
#
# Pinned inputs (checked below): Linux 6.18.65 tarball, BusyBox 1.36.1 tarball, GCC 13.3.0
# (mips-linux-gnu, Ubuntu 24.04 cross), Harmony-NG v4.0.0 config/DTS/patches (vendored here).
# The image is only for mtd1 (0xF0000 = 983,040 bytes, header included); the build fails if it
# does not fit. mtd0, mtd2, mtd3, mtd4, mtd5 and mtd6 are never written by anything here.
set -euo pipefail

KVER=6.18.65
KSHA256=c92606f956f09dc50b5a0e2af9e86763fce27ada1647de97f8d1ac8cfc95801d
KURL="https://cdn.kernel.org/pub/linux/kernel/v6.x/linux-$KVER.tar.xz"
BBVER=1.36.1
BBSHA256=b8cc24c9574d809e7279c3be349795c5d5ceb6fdf19ca709f80cde50e47de314
BBURL="https://busybox.net/downloads/busybox-$BBVER.tar.bz2"
GCC_VERSION=13.3.0
SLOT_SIZE=$((0xF0000))   # mtd1 "kernel", stock /proc/mtd
LOADADDR=0x80060000      # Harmony-NG v4: bootm unpacks the kernel here on this U-Boot
IMAGE_NAME="Linux-$KVER-k6s1b"
DTS=ar9330_logitech_harmony-hub

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
DL="${DL:-$HOME/kbuild6}"
WORK="${WORK:-$HOME/kbuild6/work-s1b}"
OUT_DIR="${OUT_DIR:-$HERE/out}"
JOBS="${JOBS:-$(nproc)}"
CROSS=mips-linux-gnu-

# Reproducible: fixed build user/host/time (SOURCE_DATE_EPOCH may be set by the caller).
export SOURCE_DATE_EPOCH="${SOURCE_DATE_EPOCH:-1796428800}"   # 2026-12-05 00:00 UTC
export KBUILD_BUILD_TIMESTAMP="$(LC_ALL=C date -u -d "@$SOURCE_DATE_EPOCH")"
export KBUILD_BUILD_USER=harmony KBUILD_BUILD_HOST=k6s1b KBUILD_BUILD_VERSION=1

for t in ${CROSS}gcc flex bison bc xz mkimage python3 dtc; do
    command -v "$t" >/dev/null || { echo "Error: $t not found (use docker.sh)" >&2; exit 1; }
done
gccv="$(${CROSS}gcc -dumpfullversion)"
[ "$gccv" = "$GCC_VERSION" ] || { echo "Error: ${CROSS}gcc is $gccv, pinned $GCC_VERSION" >&2; exit 1; }

fetch() {  # $1 url, $2 file, $3 sha256
    [ -f "$2" ] || { mkdir -p "$(dirname "$2")"; curl -fsSL -o "$2.part" "$1" && mv "$2.part" "$2"; }
    echo "$3  $2" | sha256sum -c --quiet - || { echo "Error: $2 is not the pinned file" >&2; exit 1; }
}

KTAR="$DL/linux-$KVER.tar.xz"
SRC="$WORK/linux-$KVER"
mkdir -p "$WORK" "$OUT_DIR"

prepare_source() {
    # unpacked and patched once per set of patches; the DTS is copied on every build
    local stamp
    stamp="$(cat "$HERE"/patches/*.patch | sha256sum | cut -c1-16)"
    if [ "$(cat "$SRC/.k6s1b-prepared" 2>/dev/null)" != "$stamp" ]; then
        fetch "$KURL" "$KTAR" "$KSHA256"
        rm -rf "$SRC" "$WORK"/build-* && mkdir -p "$SRC"
        tar -xJf "$KTAR" -C "$SRC" --strip-components=1
        for p in "$HERE"/patches/*.patch; do
            patch -d "$SRC" -p1 --forward --quiet < "$p" || { echo "Error: $p does not apply" >&2; exit 1; }
        done
        echo "dtb-\$(CONFIG_ATH79) += $DTS.dtb" >> "$SRC/arch/mips/boot/dts/qca/Makefile"
        echo "$stamp" > "$SRC/.k6s1b-prepared"
    fi
    cmp -s "$HERE/$DTS.sprint1.dts" "$SRC/arch/mips/boot/dts/qca/$DTS.dts" ||
        cp "$HERE/$DTS.sprint1.dts" "$SRC/arch/mips/boot/dts/qca/$DTS.dts"
}

# $1 build dir, $2 defconfig, then fragments merged in order; the ones after "--" are this
# sprint's overlays: each of their lines must hold in the final .config (a typo or a missing
# dependency fails the build). Lines of the fragments before "--" that the overlays changed are
# listed in config-diff.txt.
configure() {
    local b="$1" def="$2"; shift 2
    local mk=(make -C "$SRC" O="$b" ARCH=mips CROSS_COMPILE="$CROSS") frags=() strict=() seen=0 f
    for f in "$@"; do
        if [ "$f" = -- ]; then seen=1; continue; fi
        frags+=("$f"); [ "$seen" = 1 ] && strict+=("$f")
    done
    mkdir -p "$b"
    "${mk[@]}" "$def" > /dev/null
    (cd "$b" && "$SRC/scripts/kconfig/merge_config.sh" -m .config "${frags[@]}" > merge.log)
    "${mk[@]}" olddefconfig > /dev/null
    [ "${#strict[@]}" = 0 ] && strict=("${frags[@]}")
    python3 - "$b/.config" "${strict[@]}" <<'PY'
import re, sys
def opts(lines):
    out = {}
    for line in lines:
        line = line.strip()
        m = re.match(r'^(CONFIG_\w+)=(.*)$', line) or re.match(r'^# (CONFIG_\w+) is not set$', line)
        if m:
            out[m.group(1)] = line
    return out
have = opts(open(sys.argv[1]))
want = {}
for frag in sys.argv[2:]:
    want.update(opts(open(frag)))
bad = 0
for opt, line in want.items():
    got = have.get(opt)
    if line.startswith('#'):
        if got is not None and not got.startswith('#'):
            print(f"Error: {opt} is still on: {got}"); bad = 1
    elif got != line:
        print(f"Error: {line} not in .config (got {got})"); bad = 1
sys.exit(bad)
PY
}

build_hub() {
    prepare_source
    # EXPERIMENT=<fragment>: one more overlay, built in build-hub-<name> into out/<name>/ (trials)
    local b="$WORK/build-hub" ref="$WORK/build-hub-ngref" extra=()
    if [ -n "${EXPERIMENT:-}" ]; then
        local tag; tag="$(basename "$EXPERIMENT" .config)"
        b="$WORK/build-hub-$tag"; extra=("$EXPERIMENT"); OUT_DIR="$OUT_DIR/$tag"; mkdir -p "$OUT_DIR"
    fi
    configure "$b" ath79_defconfig "$HERE/harmony_hub.harmony-ng-v4.config" -- \
        "$HERE/sprint1b.config" "$HERE/sprint1b-size.config" "${extra[@]}"
    # the same tree configured with Harmony-NG v4's fragment alone: the reference of config-diff.txt
    configure "$ref" ath79_defconfig "$HERE/harmony_hub.harmony-ng-v4.config"
    grep -qxF "CONFIG_MTD_HARMONY_ONESHOT_NAME=\"$IMAGE_NAME\"" "$b/.config" ||
        { echo "Error: CONFIG_MTD_HARMONY_ONESHOT_NAME is not \"$IMAGE_NAME\"" >&2; exit 1; }
    make -C "$SRC" O="$b" ARCH=mips CROSS_COMPILE="$CROSS" -j"$JOBS" vmlinux.bin dtbs \
        > "$b/build.log" 2>&1 || { grep -n -m 30 -iE "error|warning: .*lzma" "$b/build.log" >&2; exit 1; }
    grep -n "lzma_wrapper" "$b/build.log" | grep -i warn && { echo "Error: warnings in lzma_wrapper.c" >&2; exit 1; }

    # vmlinux.bin + DTB, LZMA like the stock image and Harmony-NG (props 0x5d, 8 MB dictionary,
    # the size in the header: the Atheros U-Boot 1.1.4 decoder reads it), then the uImage
    cat "$b/arch/mips/boot/vmlinux.bin" "$b/arch/mips/boot/dts/qca/$DTS.dtb" > "$b/kernel-dtb.bin"
    xz --format=lzma --lzma1=preset=9e,dict=8MiB -c "$b/kernel-dtb.bin" > "$b/kernel-dtb.lzma"
    python3 - "$b/kernel-dtb.bin" "$b/kernel-dtb.lzma" <<'EOF'
import os, struct, sys
with open(sys.argv[2], 'r+b') as f:
    f.seek(5)
    f.write(struct.pack('<Q', os.path.getsize(sys.argv[1])))
EOF
    local entry
    entry="0x$(awk '$3 == "kernel_entry" { print $1 }' "$b/System.map")"
    mkimage -A mips -O linux -T kernel -C lzma -a "$LOADADDR" -e "$entry" -n "$IMAGE_NAME" \
        -d "$b/kernel-dtb.lzma" "$OUT_DIR/harmony-hub-k6s1b.uImage" > /dev/null

    cp "$b/.config" "$OUT_DIR/harmony-hub-k6s1b.config"
    cp "$b/System.map" "$OUT_DIR/harmony-hub-k6s1b.System.map"
    cp "$b/arch/mips/boot/dts/qca/$DTS.dtb" "$OUT_DIR/$DTS.k6s1b.dtb"
    dtc -I dtb -O dts -o "$OUT_DIR/$DTS.k6s1b.decompiled.dts" "$OUT_DIR/$DTS.k6s1b.dtb" 2>/dev/null
    "$SRC/scripts/diffconfig" "$ref/.config" "$b/.config" > "$OUT_DIR/config-diff.txt" || true
    local size vm
    size=$(stat -c %s "$OUT_DIR/harmony-hub-k6s1b.uImage")
    vm=$(stat -c %s "$b/kernel-dtb.bin")
    echo "harmony-hub-k6s1b.uImage: $size bytes (mtd1 holds $SLOT_SIZE, $((SLOT_SIZE - size)) free); vmlinux+dtb $vm bytes, entry $entry"
    if [ "$size" -gt "$SLOT_SIZE" ]; then
        echo "Error: the image does not fit mtd1 ($size > $SLOT_SIZE)" >&2
        exit 2
    fi
}

build_malta() {
    prepare_source
    local b="$WORK/build-malta"
    configure "$b" malta_defconfig "$HERE/qemu/malta-test.config"
    make -C "$SRC" O="$b" ARCH=mips CROSS_COMPILE="$CROSS" -j"$JOBS" vmlinux \
        > "$b/build.log" 2>&1 || { grep -n -m 30 -i "error" "$b/build.log" >&2; exit 1; }
    cp "$b/vmlinux" "$OUT_DIR/vmlinux-malta"
    echo "vmlinux-malta: $(stat -c %s "$OUT_DIR/vmlinux-malta") bytes"
}

build_busybox() {
    local tar="$DL/busybox-$BBVER.tar.bz2" b="$WORK/busybox-$BBVER"
    fetch "$BBURL" "$tar" "$BBSHA256"
    rm -rf "$b" && tar -xjf "$tar" -C "$WORK"
    make -C "$b" CROSS_COMPILE="$CROSS" defconfig > /dev/null
    # static; tc does not build against Linux >= 6.8 headers (CBQ removed), not needed here
    sed -i -e 's/^# CONFIG_STATIC is not set/CONFIG_STATIC=y/' -e 's/^CONFIG_TC=y/# CONFIG_TC is not set/' \
        "$b/.config"
    make -C "$b" CROSS_COMPILE="$CROSS" oldconfig < /dev/null > /dev/null
    make -C "$b" CROSS_COMPILE="$CROSS" -j"$JOBS" busybox > "$b/build.log" 2>&1 \
        || { tail -30 "$b/build.log" >&2; exit 1; }
    cp "$b/busybox" "$OUT_DIR/busybox-mips-static"
    file "$OUT_DIR/busybox-mips-static"
}

case "${1:-all}" in
    hub) build_hub ;;
    malta) build_malta ;;
    busybox) build_busybox ;;
    all) build_hub; build_malta; build_busybox ;;
    *) echo "usage: $0 hub|malta|busybox|all" >&2; exit 1 ;;
esac
