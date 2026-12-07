#!/bin/bash
# Linux 6.18.65 for Hub 2's two kernel slots, booting the stock root with a writable mtd4 upper. The
# Wi-Fi stack, Bluetooth, the Hub drivers (Harmony-NG's harmony_pimento/cc2544/i2s) and the
# nl80211 supplicant live on the data partition (/data/kernel6/<release>/, out/k6s1e-data.tar),
# loaded by the initramfs. Linux host only: run it through
# docker.sh (pinned Ubuntu 24.04 image, Dockerfile) or on an ubuntu-latest CI runner.
#
#   build.sh hub      harmony-hub-k6s1e.uImage (+ .config, System.map, DTB, config-diff.txt) and
#                     k6s1e-data.tar (modules + supplicant for /data/kernel6/<release>/)
#   build.sh malta    vmlinux-malta: QEMU malta big-endian kernel, same source/patches/fs options,
#                     for the off-hub file system and boot-path tests (qemu/qemu_test.sh)
#   build.sh busybox  static MIPS BusyBox for the QEMU test initramfs
#   build.sh qemu-ap  nl80211 supplicant with AP mode for QEMU only
#   build.sh all      all three
#
# Pinned inputs (checked below): Linux 6.18.65 tarball, BusyBox 1.36.1 tarball, GCC 13.3.0
# (mips-linux-gnu, Ubuntu 24.04 cross), and the vendored Harmony-NG kernel sources.
# The build fails if the uImage (with header) exceeds 0x1e0000 bytes (both slots) and reports
# whether it fits mtd1 alone (0xf0000).
set -euo pipefail

KVER=6.18.65
KSHA256=c92606f956f09dc50b5a0e2af9e86763fce27ada1647de97f8d1ac8cfc95801d
KURL="https://cdn.kernel.org/pub/linux/kernel/v6.x/linux-$KVER.tar.xz"
BBVER=1.36.1
BBSHA256=b8cc24c9574d809e7279c3be349795c5d5ceb6fdf19ca709f80cde50e47de314
BBURL="https://busybox.net/downloads/busybox-$BBVER.tar.bz2"
MUSLVER=1.2.5
MUSLSHA256=a9a118bbe84d8764da0ea0d28b3ab3fae8477fc7e4085d90102b8596fc7c75e4
WPAVER=2.11
WPASHA256=912ea06f74e30a8e36fbb68064d6cdff218d8d591db0fc5d75dee6c81ac7fc0a
# OpenWrt libnl-tiny source revision.
NLCOMMIT=40493a655d8caa2ccf5206dde1e733abe2920432
NLSHA256=a3f0456006b72352f0ccc9a653eb2428a03bc3ff3c6987a858b0c060ac19b181
GCC_VERSION=13.3.0
SLOT_SIZE=$((0x1E0000))  # mtd1 "kernel" + mtd2 "kernel2", stock /proc/mtd
ONE_SLOT=$((0xF0000))    # mtd1 "kernel" alone
LOADADDR=0x80060000      # bootm unpacks the kernel here on this U-Boot
TAG=k6s1e
IMAGE_NAME="Linux-$KVER-$TAG"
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
export KBUILD_BUILD_USER=harmony KBUILD_BUILD_HOST=k6s1c KBUILD_BUILD_VERSION=1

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

build_supplicant() {
    local m="$WORK/musl-$MUSLVER" w="$WORK/wpa_supplicant-$WPAVER"
    local sys="$WORK/musl-sysroot" nl="$WORK/libnl-tiny-$NLCOMMIT"
    local cc="${CROSS}gcc" includes output="$WORK/sprint1c-wpa_supplicant"
    # Use the pinned compiler's O32 FP ABI for both libc and libgcc. The
    # Hub's 24Kc executes floating-point instructions through MIPS FP emulation.
    local flags="-Os -ffunction-sections -fdata-sections"
    local m_tar="$DL/musl-$MUSLVER.tar.gz" w_tar="$DL/wpa_supplicant-$WPAVER.tar.gz"
    local nl_tar="$DL/libnl-tiny-${NLCOMMIT:0:7}.tar.gz"

    fetch "https://musl.libc.org/releases/musl-$MUSLVER.tar.gz" "$m_tar" "$MUSLSHA256"
    fetch "https://w1.fi/releases/wpa_supplicant-$WPAVER.tar.gz" "$w_tar" "$WPASHA256"
    fetch "https://codeload.github.com/openwrt/libnl-tiny/tar.gz/$NLCOMMIT" "$nl_tar" "$NLSHA256"
    tar -xzf "$m_tar" -C "$WORK"
    (cd "$m" && CC="${CROSS}gcc" CFLAGS="$flags" ./configure --target=mips-linux-gnu \
        --prefix="$sys" --disable-shared && make clean && make -j"$JOBS" && make install) \
        > "$WORK/musl-build.log" 2>&1 || { tail -n 30 "$WORK/musl-build.log" >&2; return 1; }
    includes="-nostdinc -isystem $sys/include -isystem $("$cc" -print-file-name=include) -idirafter /usr/mips-linux-gnu/include"

    tar -xzf "$nl_tar" -C "$WORK"
    (
        cd "$nl"
        for source in *.c; do
            "$cc" $flags $includes -D_GNU_SOURCE -Iinclude -c "$source" -o "${source%.c}.o"
        done
        "${CROSS}ar" rcs libnl-tiny.a ./*.o
    )
    tar -xzf "$w_tar" -C "$WORK"
    cp "$HERE/initramfs/wpa.config" "$w/wpa_supplicant/.config"
    if [ "${1:-}" = ap ]; then
        echo 'CONFIG_AP=y' >> "$w/wpa_supplicant/.config"
        output="$OUT_DIR/qemu-wpa-ap"
    fi
    make -C "$w/wpa_supplicant" PKG_CONFIG=false clean > /dev/null
    make -C "$w/wpa_supplicant" -j"$JOBS" CC="$cc" PKG_CONFIG=false \
        EXTRA_CFLAGS="$flags $includes -D_GNU_SOURCE -I$nl/include -flto" \
        LDFLAGS="-static -no-pie -nostdlib -Wl,--gc-sections -L$nl -L$sys/lib $sys/lib/crt1.o -flto" \
        EXTRALIBS="-lc -lgcc" wpa_supplicant \
        > "$WORK/wpa-build.log" 2>&1 || { tail -n 40 "$WORK/wpa-build.log" >&2; return 1; }
    "${CROSS}strip" -o "$output" "$w/wpa_supplicant/wpa_supplicant"
}

build_initramfs() {
    local b="$1"
    "${CROSS}gcc" -Os -Wall -Wextra -Werror -ffreestanding -fno-pic \
        -fno-stack-protector -static -nostdlib -fno-ident -no-pie -s \
        -march=mips32r2 -mabi=32 -G0 -mno-abicalls -Wl,--build-id=none \
        -I "$SRC/tools/include/nolibc" -DKRELEASE="\"$KVER-harmony-$TAG\"" \
        "$HERE/initramfs/init.c" -o "$b/sprint1c-init"
    cp "$HERE/initramfs/init.list" "$b/sprint1c-initramfs.list"
    cp "$HERE/initramfs/recovery.sh" "$b/sprint1f-recovery.sh"
}

build_hub() {
    prepare_source
    local b="$WORK/build-hub" ref="$WORK/build-hub-ngref"
    # The same tree with the vendored Harmony-NG fragment alone: reference for config-diff.txt.
    configure "$ref" ath79_defconfig "$HERE/harmony_hub.harmony-ng-v4.config"
    # With MODULES=n, Kconfig can promote old =m settings to built-ins. Drop
    # the reference's module settings first, then enable boot-critical drivers.
    mkdir -p "$b"
    sed -n -E 's/^(CONFIG_[A-Z0-9_]+)=m$/# \1 is not set/p' \
        "$ref/.config" > "$b/no-modules.config"
    # Exported symbols nothing uses are dropped (and then their code, by dead-code elimination);
    # ksyms-extmod.txt keeps those the out-of-tree Hub drivers need (nm -u of drivers/*.ko).
    printf 'CONFIG_TRIM_UNUSED_KSYMS=y\nCONFIG_UNUSED_KSYMS_WHITELIST="%s"\n' "$HERE/ksyms-extmod.txt" \
        > "$b/trim.config"
    configure "$b" ath79_defconfig "$HERE/harmony_hub.harmony-ng-v4.config" "$b/no-modules.config" -- \
        "$HERE/sprint1b.config" "$HERE/sprint1b-size.config" "$HERE/sprint1c.config" \
        "$HERE/sprint1e.config" "$b/trim.config" ${EXTRA_CONFIG:-}
    build_initramfs "$b"
    make -C "$SRC" O="$b" ARCH=mips CROSS_COMPILE="$CROSS" -j"$JOBS" vmlinux.bin dtbs modules \
        > "$b/build.log" 2>&1 || { grep -n -m 30 -iE "error|warning: .*lzma" "$b/build.log" >&2; exit 1; }
    build_data "$b"
    grep -n "lzma_wrapper" "$b/build.log" | grep -i warn && { echo "Error: warnings in lzma_wrapper.c" >&2; exit 1; }

    # vmlinux.bin + DTB, LZMA like the stock image and Harmony-NG (props 0x5d, 8 MB dictionary,
    # the size in the header: the Atheros U-Boot 1.1.4 decoder reads it), then the uImage
    cat "$b/arch/mips/boot/vmlinux.bin" "$b/arch/mips/boot/dts/qca/$DTS.dtb" > "$b/kernel-dtb.bin"
    xz --format=lzma --lzma1=preset=9e,dict=8MiB${LZMA_EXTRA:-} -c "$b/kernel-dtb.bin" > "$b/kernel-dtb.lzma"
    python3 - "$b/kernel-dtb.bin" "$b/kernel-dtb.lzma" <<'EOF'
import os, struct, sys
with open(sys.argv[2], 'r+b') as f:
    f.seek(5)
    f.write(struct.pack('<Q', os.path.getsize(sys.argv[1])))
EOF
    local entry
    entry="0x$(awk '$3 == "kernel_entry" { print $1 }' "$b/System.map")"
    mkimage -A mips -O linux -T kernel -C lzma -a "$LOADADDR" -e "$entry" -n "$IMAGE_NAME" \
        -d "$b/kernel-dtb.lzma" "$OUT_DIR/harmony-hub-$TAG.uImage" > /dev/null

    cp "$b/.config" "$OUT_DIR/harmony-hub-$TAG.config"
    cp "$b/System.map" "$OUT_DIR/harmony-hub-$TAG.System.map"
    cp "$b/arch/mips/boot/dts/qca/$DTS.dtb" "$OUT_DIR/$DTS.$TAG.dtb"
    dtc -I dtb -O dts -o "$OUT_DIR/$DTS.$TAG.decompiled.dts" "$OUT_DIR/$DTS.$TAG.dtb" 2>/dev/null
    "$SRC/scripts/diffconfig" "$ref/.config" "$b/.config" > "$OUT_DIR/config-diff.txt" || true
    local size vm
    size=$(stat -c %s "$OUT_DIR/harmony-hub-$TAG.uImage")
    vm=$(stat -c %s "$b/kernel-dtb.bin")
    echo "harmony-hub-$TAG.uImage: $size bytes; mtd1 alone holds $ONE_SLOT ($((ONE_SLOT - size)) free), both slots $SLOT_SIZE; vmlinux+dtb $vm bytes, entry $entry"
    if [ "$size" -le "$ONE_SLOT" ]; then echo "FITS ONE SLOT (mtd1); mtd2 keeps stock"; else echo "DOES NOT FIT mtd1 alone: two-slot image, no fallback"; fi
    if [ "$size" -gt "$SLOT_SIZE" ]; then
        echo "Error: the image does not fit mtd1+mtd2 ($size > $SLOT_SIZE)" >&2
        exit 2
    fi
}

# Modules (kernel + Harmony-NG's out-of-tree Hub drivers) and the nl80211 supplicant, staged as
# /data/kernel6/<release>/ for the data partition: *.ko, load.list (dependency order, one file
# per line, read by the initramfs), wpa_supplicant, MD5SUMS.
build_data() {
    local b="$1" st="$1/data-stage" rel="$KVER-harmony-$TAG"
    local mk=(make -C "$SRC" O="$b" ARCH=mips CROSS_COMPILE="$CROSS")
    "${mk[@]}" -j"$JOBS" M="$HERE/drivers" MO="$b/extmod" modules > "$b/extmod.log" 2>&1 ||
        { tail -n 30 "$b/extmod.log" >&2; exit 1; }
    rm -rf "$st" && mkdir -p "$st"
    "${mk[@]}" INSTALL_MOD_PATH="$st" INSTALL_MOD_STRIP=1 DEPMOD=true modules_install > /dev/null
    "${mk[@]}" INSTALL_MOD_PATH="$st" INSTALL_MOD_STRIP=1 DEPMOD=true M="$HERE/drivers" MO="$b/extmod" \
        modules_install > /dev/null
    depmod -b "$st" "$rel"
    local d="$st/kernel6/$rel"
    mkdir -p "$d"
    python3 - "$st/lib/modules/$rel" "$d" "${HUB_MODULES}" <<'PY'
import os, re, shutil, sys
root, out, wanted = sys.argv[1], sys.argv[2], sys.argv[3].split()
deps = {}
for line in open(os.path.join(root, 'modules.dep')):
    mod, _, rest = line.partition(':')
    deps[mod] = rest.split()
byname = {os.path.basename(m)[:-3]: m for m in deps}
order, seen = [], set()
def visit(m):
    if m in seen:
        return
    seen.add(m)
    for d in deps[m]:
        visit(d)
    order.append(m)
# every built module is loaded (request_module cannot work: stock modprobe is 2.6.31's);
# the named ones first, in that order
wanted += sorted(n for n in byname if n not in wanted)
for w in wanted:
    if w not in byname:
        sys.exit(f"Error: module {w} was not built")
    visit(byname[w])
with open(os.path.join(out, 'load.list'), 'w') as f:
    for m in order:
        name = os.path.basename(m)
        shutil.copy(os.path.join(root, m), os.path.join(out, name))
        f.write(name + '\n')
print('modules: ' + ' '.join(os.path.basename(m) for m in order))
PY
    cp "$WORK/sprint1c-wpa_supplicant" "$d/wpa_supplicant"
    (cd "$d" && md5sum * > MD5SUMS)
    tar -C "$st" --owner=0 --group=0 --numeric-owner --mtime="@$SOURCE_DATE_EPOCH" --sort=name \
        -cf "$OUT_DIR/$TAG-data.tar" "kernel6/$rel"
    echo "$TAG-data.tar: $(du -sb "$d" | cut -f1) bytes in kernel6/$rel ($(wc -l < "$d/load.list") modules)"
}

# load order roots, then every other module; dependencies first. g_serial looks its functions up
# by name (usb_f_acm, usb_f_obex, usb_f_serial: no symbol dependency), so they go before it.
HUB_MODULES="overlay phy-ath79-usb ci_hdrc_usb2 u_serial usb_f_acm usb_f_obex usb_f_serial g_serial harmony_pimento evdev harmony_cc2544 harmony_i2s"

build_malta() {
    prepare_source
    local b="$WORK/build-malta"
    configure "$b" malta_defconfig "$HERE/qemu/malta-test.config"
    build_initramfs "$b"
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
    hub) build_supplicant; build_hub ;;
    malta) build_supplicant; build_malta ;;
    busybox) build_busybox ;;
    supplicant) build_supplicant ;;
    qemu-ap) build_supplicant ap ;;
    all) build_supplicant; build_hub; build_malta; build_busybox ;;
    *) echo "usage: $0 hub|malta|busybox|supplicant|qemu-ap|all" >&2; exit 1 ;;
esac
