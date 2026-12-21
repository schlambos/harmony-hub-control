#!/bin/bash
# Linux 6.18.65 for Hub 2's two kernel slots, booting the stock root with a writable mtd4 upper. The
# Wi-Fi, Bluetooth, the Hub drivers and the nl80211 supplicant boot from a versioned
# module set on mtd5. A small WPA2 recovery stack is also built into the image.
# Linux host only: run it through
# docker.sh (pinned Ubuntu 24.04 image, Dockerfile) or on an ubuntu-latest CI runner.
#
#   build.sh hub      harmony-hub-k6s2.uImage (+ .config, System.map, DTB, config-diff.txt) and
#                     k6s2-modules.tar (modules + supplicant for mtd5), k6s2-stage2.tar, k6-stage,
#                     k6-stage-recovery
#   build.sh loader   one-slot mtd1 kexec trampoline (harmony-hub-loader.uImage, strict <= 983,040 B)
#   build.sh malta    vmlinux-malta (+ vmlinux-malta.uImage, qemu-stage2.tar): QEMU malta BE kernel
#   build.sh malta-loader  vmlinux-malta-loader: QEMU malta one-slot kexec trampoline test kernel
#   build.sh busybox  static MIPS BusyBox for the QEMU test initramfs
#   build.sh mtdflash static MIPS mtdflash binary (header-last mtd1/mtd2 writer)
#   build.sh stage-recovery static MIPS k6-stage-recovery (recovery image onto the stock mtd5)
#   build.sh qemu-ap  standalone nl80211 AP fixture for QEMU
#   build.sh malta-cut  QEMU-only migration binary that pauses after one move
#   build.sh all      hub, loader, malta, malta-loader, busybox, mtdflash
#
# Pinned inputs (checked below): Linux 6.18.65 tarball, BusyBox 1.36.1 tarball, GCC 13.3.0
# (mips-linux-gnu, Ubuntu 24.04 cross), wolfSSL 5.9.4 (mtd5 supplicant backend), and the
# vendored Harmony-NG kernel sources.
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
# wolfSSL 5.9.4 (GPLv3, owner-approved 2026-12-08 with corresponding source published
# alongside the binary): the CONFIG_TLS=wolfssl backend that carries SAE/ECC for the
# mtd5 supplicant. Pinned GitHub release tarball; the fetch check fails on any drift.
WOLFVER=5.9.4
WOLFSHA256=7256bfc89b183a75183806c7debfa203443873b0b4a562e1b80d68e01b45ac57
WOLFURL="https://codeload.github.com/wolfSSL/wolfssl/tar.gz/refs/tags/v${WOLFVER}-stable"
GCC_VERSION=13.3.0
# Sprint 2 dongle firmware: owner-approved blobs from linux-firmware at a pinned commit
# (mediatek/mt7610u.bin under LICENCE.mediatek; rtl_bt/rtl8761bu_* under
# LICENCE.rtlwifi_firmware.txt) and regulatory.db from wireless-regdb at a pinned commit.
FWCOMMIT=eab06815cb7f4258852e0d7b3934da8e5c43637a
FWBASE="https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git/plain"
REGDBCOMMIT=412d41068c46d53467135affa1ac9a885af044c7
REGDBBASE="https://git.kernel.org/pub/scm/linux/kernel/git/wens/wireless-regdb.git/plain"
SLOT_SIZE=$((0x1E0000))  # mtd1 "kernel" + mtd2 "kernel2", stock /proc/mtd
ONE_SLOT=$((0xF0000))    # mtd1 "kernel" / "loader" alone (960 KiB)
RECOVERY_SLOT=$((0x1B0000))  # Layout R mtd2 "recovery" (1,728 KiB)
LOADADDR=0x80060000      # bootm unpacks the kernel here on this U-Boot
TAG=k6s2
IMAGE_NAME="Linux-$KVER-$TAG"
DTS=ar9330_logitech_harmony-hub
DTS_LAYOUT_R="${DTS}.layout-r"
DTS_RECOVERY="${DTS}.recovery"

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
        echo "dtb-\$(CONFIG_ATH79) += $DTS.dtb $DTS_LAYOUT_R.dtb $DTS_RECOVERY.dtb" >> "$SRC/arch/mips/boot/dts/qca/Makefile"
        echo "$stamp" > "$SRC/.k6s1b-prepared"
    fi
    cmp -s "$HERE/$DTS.sprint1.dts" "$SRC/arch/mips/boot/dts/qca/$DTS.dts" ||
        cp "$HERE/$DTS.sprint1.dts" "$SRC/arch/mips/boot/dts/qca/$DTS.dts"
    cmp -s "$HERE/$DTS_LAYOUT_R.dts" "$SRC/arch/mips/boot/dts/qca/$DTS_LAYOUT_R.dts" ||
        cp "$HERE/$DTS_LAYOUT_R.dts" "$SRC/arch/mips/boot/dts/qca/$DTS_LAYOUT_R.dts"
    cmp -s "$HERE/$DTS_RECOVERY.dts" "$SRC/arch/mips/boot/dts/qca/$DTS_RECOVERY.dts" ||
        cp "$HERE/$DTS_RECOVERY.dts" "$SRC/arch/mips/boot/dts/qca/$DTS_RECOVERY.dts"
    # Ensure existing prepared worktrees also build the Layout R + recovery DTBs.
    grep -qF "$DTS_LAYOUT_R.dtb" "$SRC/arch/mips/boot/dts/qca/Makefile" ||
        echo "dtb-\$(CONFIG_ATH79) += $DTS_LAYOUT_R.dtb $DTS_RECOVERY.dtb" >> "$SRC/arch/mips/boot/dts/qca/Makefile"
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

# Static wolfSSL against the musl sysroot, wpas backend only (the measured review
# configuration). Installs headers + libwolfssl.a under $WORK/wolfssl-install-$WOLFVER.
build_wolfssl() {  # $1 musl sysroot, $2 flags
    local sys="$1" flags="$2"
    local wolf="$WORK/wolfssl-$WOLFVER-stable" prefix="$WORK/wolfssl-install-$WOLFVER"
    local wolf_tar="$DL/wolfssl-$WOLFVER.tar.gz"
    local stamp="$WOLFSHA256:$flags"
    if [ -f "$prefix/lib/libwolfssl.a" ] && [ "$(cat "$prefix/.built-stamp" 2>/dev/null)" = "$stamp" ]; then
        return 0
    fi
    fetch "$WOLFURL" "$wolf_tar" "$WOLFSHA256"
    rm -rf "$wolf" "$prefix"
    tar -xzf "$wolf_tar" -C "$WORK"
    (
        cd "$wolf"
        # The pinned GitHub tarball ships no generated configure (the vendor zip
        # is form-gated); generate it with the image's autotools.
        ./autogen.sh > "$WORK/wolfssl-autogen.log" 2>&1 || { tail -n 40 "$WORK/wolfssl-autogen.log" >&2; exit 1; }
        CC="${CROSS}gcc" CFLAGS="$flags" CPPFLAGS="-I$sys/include" LDFLAGS="-L$sys/lib" \
            ./configure --host=mips-linux-gnu --prefix="$prefix" \
            --disable-shared --enable-static --enable-wpas --disable-examples \
            --disable-crypttests --disable-benchmark \
        && make -j"$JOBS" && make install
    ) > "$WORK/wolfssl-build.log" 2>&1 || { tail -n 40 "$WORK/wolfssl-build.log" >&2; return 1; }
    [ -f "$prefix/lib/libwolfssl.a" ] || { echo "Error: libwolfssl.a missing after build" >&2; return 1; }
    echo "$stamp" > "$prefix/.built-stamp"
}

ensure_musl_sysroot() {
    local m="$WORK/musl-$MUSLVER" sys="$WORK/musl-sysroot"
    local flags="-Os -ffunction-sections -fdata-sections"
    local m_tar="$DL/musl-$MUSLVER.tar.gz"
    local stamp="$MUSLSHA256:$flags"
    if [ -f "$sys/lib/libc.a" ] && [ "$(cat "$sys/.built-stamp" 2>/dev/null)" = "$stamp" ]; then
        return 0
    fi
    fetch "https://musl.libc.org/releases/musl-$MUSLVER.tar.gz" "$m_tar" "$MUSLSHA256"
    rm -rf "$m" "$sys"
    tar -xzf "$m_tar" -C "$WORK"
    (cd "$m" && CC="${CROSS}gcc" CFLAGS="$flags" ./configure --target=mips-linux-gnu \
        --prefix="$sys" --disable-shared && make clean && make -j"$JOBS" && make install) \
        > "$WORK/musl-build.log" 2>&1 || { tail -n 30 "$WORK/musl-build.log" >&2; return 1; }
    echo "$stamp" > "$sys/.built-stamp"
}

build_supplicant() {
    local w="$WORK/wpa_supplicant-$WPAVER"
    local sys="$WORK/musl-sysroot" nl="$WORK/libnl-tiny-$NLCOMMIT"
    local cc="${CROSS}gcc" includes output="$WORK/sprint1c-wpa_supplicant"
    # Use the pinned compiler's O32 FP ABI for both libc and libgcc. The
    # Hub's 24Kc executes floating-point instructions through MIPS FP emulation.
    local flags="-Os -ffunction-sections -fdata-sections"
    local variant="${1:-normal}"
    local w_tar="$DL/wpa_supplicant-$WPAVER.tar.gz"
    local nl_tar="$DL/libnl-tiny-${NLCOMMIT:0:7}.tar.gz"

    ensure_musl_sysroot || return 1
    fetch "https://w1.fi/releases/wpa_supplicant-$WPAVER.tar.gz" "$w_tar" "$WPASHA256"
    fetch "https://codeload.github.com/openwrt/libnl-tiny/tar.gz/$NLCOMMIT" "$nl_tar" "$NLSHA256"
    includes="-nostdinc -isystem $sys/include -isystem $("$cc" -print-file-name=include) -idirafter /usr/mips-linux-gnu/include"

    if [ ! -f "$nl/libnl-tiny.a" ]; then
        tar -xzf "$nl_tar" -C "$WORK"
        (
            cd "$nl"
            for source in *.c; do
                "$cc" $flags $includes -D_GNU_SOURCE -Iinclude -c "$source" -o "${source%.c}.o"
            done
            "${CROSS}ar" rcs libnl-tiny.a ./*.o
        )
    fi
    if [ "$variant" = normal ] && [ -x "$output" ] && [ -d "$w/src" ]; then
        return 0
    fi
    tar -xzf "$w_tar" -C "$WORK"
    cp "$HERE/initramfs/wpa.config" "$w/wpa_supplicant/.config"
    local wolf_cflags="" wolf_ldflags="" exlibs="-lc -lgcc"
    if [ "$variant" = ap ]; then
        output="$OUT_DIR/qemu-wpa-ap"
    elif [ "$variant" = recovery ]; then
        # The embedded rescue supplicant stays internal-TLS WPA2-only on purpose:
        # it is the known-good fallback when the mtd5 set (and its wolfSSL
        # supplicant) cannot be used at all.
        sed -i '/^CONFIG_DEBUG_SYSLOG=/d' "$w/wpa_supplicant/.config"
        cat "$HERE/initramfs/wpa-recovery.config" >> "$w/wpa_supplicant/.config"
        flags="$flags -Oz"
        output="$WORK/recovery-wpa_supplicant"
    fi
    if [ "$variant" != recovery ]; then
        # Normal + AP: wolfSSL backend with SAE and PMF. CONFIG_AP=y stays: the
        # module-store supplicant also serves the 6.18 recovery AP. (2.11 has no
        # CONFIG_IEEE80211W build switch — PMF is the per-network ieee80211w=
        # policy — but the pin is kept so the requested feature set is explicit
        # and greppable; an unknown make variable is inert.)
        build_wolfssl "$sys" "$flags" || return 1
        local wolf_prefix="$WORK/wolfssl-install-$WOLFVER"
        sed -i -e '/^CONFIG_TLS=internal$/d' -e '/^CONFIG_INTERNAL_LIBTOMMATH=/d' \
            "$w/wpa_supplicant/.config"
        cat >> "$w/wpa_supplicant/.config" <<EOF
CONFIG_TLS=wolfssl
CONFIG_SAE=y
CONFIG_IEEE80211W=y
CONFIG_AP=y
EOF
        wolf_cflags=" -I$wolf_prefix/include"
        wolf_ldflags=" -L$wolf_prefix/lib"
        exlibs="-lwolfssl -lm -lc -lgcc"
    fi
    make -C "$w/wpa_supplicant" PKG_CONFIG=false clean > /dev/null
    local make_args=(CC="$cc" PKG_CONFIG=false
        EXTRA_CFLAGS="$flags $includes -D_GNU_SOURCE -I$nl/include$wolf_cflags -flto"
        LDFLAGS="-static -no-pie -nostdlib -Wl,--gc-sections -L$nl -L$sys/lib$wolf_ldflags $sys/lib/crt1.o -flto"
        EXTRALIBS="$exlibs")
    make -C "$w/wpa_supplicant" -j"$JOBS" "${make_args[@]}" wpa_supplicant \
        > "$WORK/wpa-build.log" 2>&1 || { tail -n 40 "$WORK/wpa-build.log" >&2; return 1; }
    "${CROSS}strip" -o "$output" "$w/wpa_supplicant/wpa_supplicant"
    if [ "$variant" = ap ]; then
        # Test fixture only (never shipped): a real wpa_cli binary for the
        # hwsim tests. 2.11 builds wpa_cli as a separate program; the
        # shipped module-store binary stays supplicant-only (the stock
        # rootfs has its own wpa_cli for the control socket).
        make -C "$w/wpa_supplicant" -j"$JOBS" "${make_args[@]}" LIBS_c="$exlibs" wpa_cli \
            >> "$WORK/wpa-build.log" 2>&1 || { tail -n 40 "$WORK/wpa-build.log" >&2; return 1; }
        "${CROSS}strip" -o "$OUT_DIR/qemu-wpa-cli" "$w/wpa_supplicant/wpa_cli"
    fi
}

init_flags=(-Os -ffreestanding -fno-pic -fno-stack-protector -fno-ident
            -march=mips32r2 -mabi=32 -G0 -mno-abicalls)

build_initramfs() {
    local b="$1" set_dir="${2:-}" variant="${3:-}" dongle_id="${4:-}" dongle_pack_id="${5:-}"
    local core_pack_id="${6:-}" id="" wpa_src="$WORK/wpa_supplicant-$WPAVER/src"
    local list="$b/sprint1c-initramfs.list" module
    local init_extra=()
    if [ "$variant" = cut ]; then init_extra=(-DK6_MIGRATION_CUT_TEST); fi
    if [ "$variant" = norescue ]; then init_extra+=(-DK6_NORESCUE); fi
    case "$b" in */build-malta) init_extra+=(-DK6_MALTA_TEST) ;; esac
    cp "$HERE/initramfs/init.list" "$b/sprint1c-initramfs.list"
    cp "$HERE/initramfs/recovery.sh" "$b/sprint1f-recovery.sh"
    fetch_regdb "$b"
    if [ -n "$set_dir" ]; then
        id="$(sha256sum "$set_dir/SHA256SUMS" | cut -d ' ' -f1)"
        if [ "$variant" != norescue ]; then
            # All of these modules come from the same build as the cache set. Keep
            # the fallback in the uImage so neither flash filesystem supplies its code.
            echo "dir /rescue 0700 0 0" >> "$list"
            echo "file /rescue/load.list rescue.list 0400 0 0" >> "$list"
            # Sprint 2 (G): no supplicant binary in the image (~512 KB). Recovery borrows
            # the userspace supplicant from any staged set on mtd5 (no vermagic on a
            # userspace binary); the embedded rescue modules are this build's own.
            mkdir -p "$b/rescue-modules"
            while IFS= read -r module; do
                cp "$set_dir/$module" "$b/rescue-modules/$module"
                echo "file /rescue/$module rescue-modules/$module 0400 0 0" >> "$list"
            done < "$b/rescue.list"
        fi
    fi
    "${CROSS}gcc" "${init_flags[@]}" -ffunction-sections -I "$wpa_src/utils" \
        -c "$wpa_src/crypto/sha256-internal.c" -o "$b/init-sha256.o"
    "${CROSS}gcc" "${init_flags[@]}" -Wall -Wextra -Werror -static -nostdlib -no-pie -s \
        -Wl,--build-id=none,--gc-sections -I "$SRC/tools/include/nolibc" -I "$wpa_src/crypto" \
        "${init_extra[@]}" -DMODULE_SET_ID="\"$id\"" -DDONGLE_SET_ID="\"$dongle_id\"" \
        -DDONGLE_PACK_ID="\"$dongle_pack_id\"" -DCORE_PACK_ID="\"$core_pack_id\"" \
        "$HERE/initramfs/init.c" "$b/init-sha256.o" -o "$b/sprint1c-init"
}

# Build a read-only SquashFS-xz pack (128K blocks) from a staged set directory and record
# its ID: the SHA-256 of the pack file itself, which is what /init (CORE_PACK_ID) and
# usb_port_service.sh (DONGLE_PACK_ID, from /ram/codex-dongle-pack-id) verify before
# mounting the pack read-only by loop. REVIEW_FLASH_STORAGE_LAYOUT.md §3C, Option 1.
package_pack() {  # $1 set dir (with its SHA256SUMS), $2 core|dongle, $3 output prefix
    local dir="$1" name="$2" prefix="$3" out log id
    out="$OUT_DIR/$prefix-$name.sqfs"
    log="$WORK/mksquashfs-$prefix-$name.log"
    rm -f "$out"
    # -processors 1 and SOURCE_DATE_EPOCH (exported above; mksquashfs refuses -mkfs-time
    # alongside it) keep the bytes, and so the ID, reproducible.
    mksquashfs "$dir" "$out" -b 128K -comp xz -noappend -all-root -no-xattrs -no-exports \
        -processors 1 > "$log" 2>&1 ||
        { tail -n 20 "$log" >&2; exit 1; }
    id="$(sha256sum "$out" | cut -d ' ' -f1)"
    echo "$id" > "$OUT_DIR/$prefix-$name-pack-id"
    echo "$prefix-$name.sqfs: $id ($(stat -c %s "$out") bytes)"
}

package_modules() {
    local dir="$1" name="$2" id
    # Hash files in load order. The hash of the manifest names the entire set
    # and is what /init checks before loading any of its modules.
    (cd "$dir" && { xargs -r sha256sum < load.list; sha256sum load.list wpa_supplicant; } > SHA256SUMS)
    id="$(sha256sum "$dir/SHA256SUMS" | cut -d ' ' -f1)"
    tar -C "$dir" --format=ustar --owner=0 --group=0 --numeric-owner --mtime="@$SOURCE_DATE_EPOCH" --sort=name \
        --transform "s/^\./$id/" -cf "$OUT_DIR/$name-modules.tar" .
    echo "$id" > "$OUT_DIR/$name-module-id"
    echo "$name-modules.tar: $id ($(wc -l < "$dir/load.list") modules)"
}

# regulatory.db from wireless-regdb at the pinned commit, copied into $1. cfg80211 asks
# for it once, at module init, while the initramfs is still the root, so the stage-2
# initramfs carries it at /lib/firmware/regulatory.db (init.list); the dongle set carries
# the same file for /lib/firmware in the running system.
fetch_regdb() {  # $1 target dir
    fetch "$REGDBBASE/regulatory.db?h=$REGDBCOMMIT" "$DL/fw-regulatory.db" \
        7e236caecd939c8ec98be4870bf30422f28ffef2565a38aaaa2d9ddabd0c2641
    cp "$DL/fw-regulatory.db" "$1/regulatory.db"
}

fetch_firmware() {  # $1 dongle set dir: approved firmware, flat under fw/ (stays inside
    # ustar name limits for the hub's BusyBox tar; the port service maps each file to
    # its real /lib/firmware path)
    local d="$1/fw"
    mkdir -p "$d"
    fetch "$FWBASE/mediatek/mt7610u.bin?h=$FWCOMMIT" "$DL/fw-mt7610u.bin" \
        5a4268e9021bb587426ba624b425f1e660bfc82cd63b36ad3ce6fb9ce6751760
    fetch "$FWBASE/rtl_bt/rtl8761bu_fw.bin?h=$FWCOMMIT" "$DL/fw-rtl8761bu_fw.bin" \
        1d7a9597349ad89344fa16c1913d3e39e9a12e966e417ca16871bc79bbe59edb
    fetch "$FWBASE/rtl_bt/rtl8761bu_config.bin?h=$FWCOMMIT" "$DL/fw-rtl8761bu_config.bin" \
        6c28a3f07c6a30ed208c4b64862a23f02b7d93543ea980edd24df16bab45095f
    fetch_regdb "$d"
    cp "$DL/fw-mt7610u.bin" "$d/mt7610u.bin"
    cp "$DL/fw-rtl8761bu_fw.bin" "$d/rtl8761bu_fw.bin"
    cp "$DL/fw-rtl8761bu_config.bin" "$d/rtl8761bu_config.bin"
    fetch "$FWBASE/rtw88/rtw8822b_fw.bin?h=$FWCOMMIT" "$DL/fw-rtw8822b_fw.bin" \
        a72da690597bfa99d8eb6fc2ab090d18d8ad92ac2befd35db1c9e3662d8d8418
    cp "$DL/fw-rtw8822b_fw.bin" "$d/rtw8822b_fw.bin"
    fetch "$FWBASE/rtl_bt/rtl8822b_fw.bin?h=$FWCOMMIT" "$DL/fw-rtl8822b_fw.bin" \
        eecef2c3b2ff03c3a41292a93a25eca6f4ec38eb4a7491a3651b530be89a04fc
    fetch "$FWBASE/rtl_bt/rtl8822b_config.bin?h=$FWCOMMIT" "$DL/fw-rtl8822b_config.bin" \
        ea082136d5285655372e3805cd50d961bd7d42085c6fc1058a115a7e844df9c1
    cp "$DL/fw-rtl8822b_fw.bin" "$d/rtl8822b_fw.bin"
    cp "$DL/fw-rtl8822b_config.bin" "$d/rtl8822b_config.bin"
}

package_dongle() {  # $1 dongle set dir: SHA256SUMS over every file, tar named by its hash
    local dir="$1" id
    (cd "$dir" && find . -type f ! -name SHA256SUMS | LC_ALL=C sort | tr '\n' '\0' |
        xargs -0 sha256sum > SHA256SUMS)
    id="$(sha256sum "$dir/SHA256SUMS" | cut -d ' ' -f1)"
    tar -C "$dir" --format=ustar --owner=0 --group=0 --numeric-owner --mtime="@$SOURCE_DATE_EPOCH" --sort=name \
        --transform "s/^\./$id/" -cf "$OUT_DIR/$TAG-dongle-modules.tar" .
    echo "$id" > "$OUT_DIR/$TAG-dongle-id"
    echo "$TAG-dongle-modules.tar: $id"
}

package_stage2() {  # $1 uImage path, $2 bundle prefix (e.g. k6s2 or qemu)
    local uimg="$1" name="$2" st="$WORK/stage2-pkg-$2" id
    rm -rf "$st" && mkdir -p "$st"
    cp "$uimg" "$st/kernel.uImage"
    (cd "$st" && sha256sum kernel.uImage > SHA256SUMS)
    id="$(sha256sum "$st/SHA256SUMS" | cut -d ' ' -f1)"
    tar -C "$st" --format=ustar --owner=0 --group=0 --numeric-owner --mtime="@$SOURCE_DATE_EPOCH" --sort=name \
        --transform "s/^\./$id/" -cf "$OUT_DIR/$name-stage2.tar" .
    echo "$id" > "$OUT_DIR/$name-stage2-id"
    echo "$name-stage2.tar: $id ($(stat -c %s "$uimg") bytes)"
}

build_loader_init() {
    local b="$1" extra="${2:-}" wpa_src="$WORK/wpa_supplicant-$WPAVER/src"
    if [ ! -d "$wpa_src" ]; then
        local w_tar="$DL/wpa_supplicant-$WPAVER.tar.gz"
        fetch "https://w1.fi/releases/wpa_supplicant-$WPAVER.tar.gz" "$w_tar" "$WPASHA256"
        tar -xzf "$w_tar" -C "$WORK"
    fi
    cp "$HERE/initramfs/loader.list" "$b/loader-initramfs.list"
    "${CROSS}gcc" "${init_flags[@]}" -ffunction-sections -I "$wpa_src/utils" \
        -c "$wpa_src/crypto/sha256-internal.c" -o "$b/loader-sha256.o"
    "${CROSS}gcc" "${init_flags[@]}" -Wall -Wextra -Werror -static -nostdlib -no-pie -s \
        -Wl,--build-id=none,--gc-sections -I "$SRC/tools/include/nolibc" -I "$wpa_src/crypto" \
        -I "$HERE/initramfs" $extra "$HERE/initramfs/loader-init.c" "$b/loader-sha256.o" -o "$b/loader-init"
}

pack_hub_uimage() { # $1 vmlinux.bin, $2 dtb, $3 System.map, $4 uImage name, $5 output uImage, $6 work prefix
    local vmb="$1" dtb="$2" smap="$3" iname="$4" out="$5" wp="$6"
    cat "$vmb" "$dtb" > "$wp.bin"
    xz --format=lzma --lzma1=preset=9e,dict=8MiB${LZMA_EXTRA:-,lc=1,lp=2,pb=2} -c "$wp.bin" > "$wp.lzma"
    python3 - "$wp.bin" "$wp.lzma" <<'EOF'
import os, struct, sys
with open(sys.argv[2], 'r+b') as f:
    f.seek(5)
    f.write(struct.pack('<Q', os.path.getsize(sys.argv[1])))
EOF
    local entry
    entry="0x$(awk '$3 == "kernel_entry" { print $1 }' "$smap")"
    mkimage -A mips -O linux -T kernel -C lzma -a "$LOADADDR" -e "$entry" -n "$iname" \
        -d "$wp.lzma" "$out" > /dev/null
}

build_loader() {
    prepare_source
    local b="$WORK/build-loader"
    local mk=(make -C "$SRC" O="$b" ARCH=mips CROSS_COMPILE="$CROSS" -j"$JOBS")
    configure "$b" ath79_defconfig -- "$HERE/loader.config"
    build_loader_init "$b"
    "${mk[@]}" vmlinux.bin dtbs > "$b/build.log" 2>&1 ||
        { grep -n -m 30 -i "error" "$b/build.log" >&2; exit 1; }
    local entry size vm rsize rvm
    entry="0x$(awk '$3 == "kernel_entry" { print $1 }' "$b/System.map")"
    # Stock-map loader (mtd1 <= 960 KiB, keeps stock mtd2 untouched)
    pack_hub_uimage "$b/arch/mips/boot/vmlinux.bin" "$b/arch/mips/boot/dts/qca/$DTS.dtb" \
        "$b/System.map" "Linux-$KVER-loader" "$OUT_DIR/harmony-hub-loader.uImage" "$b/kernel-dtb"
    # Layout R loader (same vmlinux + loader-init, Layout R DTB: mtd2=recovery, mtd5=store)
    pack_hub_uimage "$b/arch/mips/boot/vmlinux.bin" "$b/arch/mips/boot/dts/qca/$DTS_LAYOUT_R.dtb" \
        "$b/System.map" "Linux-$KVER-loader-r" "$OUT_DIR/harmony-hub-loader-layout-r.uImage" "$b/kernel-dtb-r"
    cp "$b/.config" "$OUT_DIR/harmony-hub-loader.config"
    cp "$b/System.map" "$OUT_DIR/harmony-hub-loader.System.map"
    cp "$b/arch/mips/boot/dts/qca/$DTS.dtb" "$OUT_DIR/$DTS.loader.dtb"
    cp "$b/arch/mips/boot/dts/qca/$DTS_LAYOUT_R.dtb" "$OUT_DIR/$DTS_LAYOUT_R.loader.dtb"
    size=$(stat -c %s "$OUT_DIR/harmony-hub-loader.uImage")
    vm=$(stat -c %s "$b/kernel-dtb.bin")
    rsize=$(stat -c %s "$OUT_DIR/harmony-hub-loader-layout-r.uImage")
    rvm=$(stat -c %s "$b/kernel-dtb-r.bin")
    echo "harmony-hub-loader.uImage: $size bytes; mtd1 holds $ONE_SLOT ($((ONE_SLOT - size)) free); vmlinux+dtb $vm bytes, entry $entry"
    echo "harmony-hub-loader-layout-r.uImage: $rsize bytes; mtd1 holds $ONE_SLOT ($((ONE_SLOT - rsize)) free); vmlinux+dtb $rvm bytes, entry $entry"
    if [ "$size" -gt "$ONE_SLOT" ] || [ "$rsize" -gt "$ONE_SLOT" ]; then
        echo "Error: one-slot loader exceeds mtd1 ($size / $rsize > $ONE_SLOT)" >&2
        exit 2
    fi
    echo "FITS ONE SLOT (mtd1)"
}

build_malta_loader() {
    prepare_source
    local b="$WORK/build-malta-loader"
    local mk=(make -C "$SRC" O="$b" ARCH=mips CROSS_COMPILE="$CROSS" -j"$JOBS")
    mkdir -p "$b"
    sed -n -E 's/^(CONFIG_[A-Z0-9_]+)=m$/# \1 is not set/p' \
        "$SRC/arch/mips/configs/malta_defconfig" > "$b/no-modules.config"
    configure "$b" malta_defconfig "$b/no-modules.config" -- "$HERE/qemu/malta-loader.config"
    build_loader_init "$b" "-DK6_MALTA_TEST"
    "${mk[@]}" vmlinux > "$b/build.log" 2>&1 ||
        { grep -n -m 30 -i "error" "$b/build.log" >&2; exit 1; }
    cp "$b/vmlinux" "$OUT_DIR/vmlinux-malta-loader"
    echo "vmlinux-malta-loader: $(stat -c %s "$OUT_DIR/vmlinux-malta-loader") bytes"
    # Also package a Malta loader uImage for the cut-mtd1 U-Boot fallback simulation.
    local mload mentry
    "${CROSS}objcopy" -O binary -R .reginfo -R .notes -R .note -R .comment -R .mdebug \
        -R .note.gnu.build-id -S "$b/vmlinux" "$b/vmlinux.bin"
    xz --format=lzma --lzma1=preset=6,dict=8MiB -c "$b/vmlinux.bin" > "$b/vmlinux.lzma"
    python3 - "$b/vmlinux.bin" "$b/vmlinux.lzma" <<'EOF'
import os, struct, sys
with open(sys.argv[2], 'r+b') as f:
    f.seek(5)
    f.write(struct.pack('<Q', os.path.getsize(sys.argv[1])))
EOF
    mload="0x$(awk '$3 == "_text" { print $1 }' "$b/System.map")"
    mentry="0x$(awk '$3 == "kernel_entry" { print $1 }' "$b/System.map")"
    mkimage -A mips -O linux -T kernel -C lzma -a "$mload" -e "$mentry" -n "Linux-$KVER-malta-loader" \
        -d "$b/vmlinux.lzma" "$OUT_DIR/vmlinux-malta-loader.uImage" > /dev/null
    echo "vmlinux-malta-loader.uImage: $(stat -c %s "$OUT_DIR/vmlinux-malta-loader.uImage") bytes"
}

build_mtdflash() {
    ensure_musl_sysroot
    local sys="$WORK/musl-sysroot" cc="${CROSS}gcc"
    local includes="-nostdinc -isystem $sys/include -isystem $("$cc" -print-file-name=include) -idirafter /usr/mips-linux-gnu/include"
    "$cc" -Os -Wall -Wextra -Werror $includes -static -no-pie -nostdlib \
        -Wl,--gc-sections -L"$sys/lib" "$sys/lib/crt1.o" \
        "$HERE/tools/mtdflash.c" -lc -lgcc -o "$OUT_DIR/mtdflash"
    "${CROSS}strip" "$OUT_DIR/mtdflash"
    echo "mtdflash: $(stat -c %s "$OUT_DIR/mtdflash") bytes"
}

build_stage_recovery() {
    ensure_musl_sysroot
    local sys="$WORK/musl-sysroot" cc="${CROSS}gcc" wpa_src="$WORK/wpa_supplicant-$WPAVER/src"
    local includes="-nostdinc -isystem $sys/include -isystem $("$cc" -print-file-name=include) -idirafter /usr/mips-linux-gnu/include"
    if [ ! -d "$wpa_src" ]; then
        local w_tar="$DL/wpa_supplicant-$WPAVER.tar.gz"
        fetch "https://w1.fi/releases/wpa_supplicant-$WPAVER.tar.gz" "$w_tar" "$WPASHA256"
        tar -xzf "$w_tar" -C "$WORK"
    fi
    "$cc" -Os $includes -I "$wpa_src/utils" \
        -c "$wpa_src/crypto/sha256-internal.c" -o "$WORK/stage-recovery-sha256.o"
    "$cc" -Os -Wall -Wextra -Werror $includes -I "$wpa_src/crypto" -static -no-pie -nostdlib \
        -Wl,--gc-sections -L"$sys/lib" "$sys/lib/crt1.o" \
        "$HERE/tools/k6-stage-recovery.c" "$WORK/stage-recovery-sha256.o" -lc -lgcc \
        -o "$OUT_DIR/k6-stage-recovery"
    "${CROSS}strip" "$OUT_DIR/k6-stage-recovery"
    echo "k6-stage-recovery: $(stat -c %s "$OUT_DIR/k6-stage-recovery") bytes"
}

# Minimal static MIPS musl BusyBox 1.36.1 for the Layout R mtd2 recovery initramfs:
# includes httpd (with CGI + reverse proxy for /status, /flash/*, /restore-stock, /reboot),
# udhcpd, ifconfig, mount/umount, ash, and core file/hash tools (~250-350 KiB static).
build_recovery_busybox() {
    ensure_musl_sysroot
    local tar="$DL/busybox-$BBVER.tar.bz2" b="$WORK/busybox-recovery-$BBVER"
    local sys="$WORK/musl-sysroot" out="$WORK/recovery-busybox"
    local stamp="$BBSHA256:musl-recovery-v3"
    if [ -x "$out" ] && [ "$(cat "$out.stamp" 2>/dev/null)" = "$stamp" ]; then
        return 0
    fi
    fetch "$BBURL" "$tar" "$BBSHA256"
    rm -rf "$b" && mkdir -p "$b" && tar -xjf "$tar" -C "$b" --strip-components=1
    local ccwrap="$b/musl-cc.sh"
    local gcc_inc="$("${CROSS}gcc" -print-file-name=include)"
    cat > "$ccwrap" <<EOF
#!/bin/sh
mode=link
for a in "\$@"; do
    case "\$a" in
        -dumpversion|-dumpmachine|--version|-v|-print-*) exec ${CROSS}gcc "\$@" ;;
        -c|-E|-S|-M|-MM) mode=compile ;;
    esac
done
if [ "\$mode" = compile ]; then
    exec ${CROSS}gcc -Os -ffunction-sections -fdata-sections -nostdinc \
        -isystem "$sys/include" -isystem "$gcc_inc" -idirafter /usr/mips-linux-gnu/include "\$@"
else
    exec ${CROSS}gcc -Os -static -no-pie -nostdlib -Wl,--gc-sections \
        -L"$sys/lib" "$sys/lib/crt1.o" "\$@" -lc -lgcc
fi
EOF
    chmod 755 "$ccwrap"
    make -C "$b" allnoconfig > /dev/null
    python3 - "$b/.config" <<'PY'
import re, sys
p = sys.argv[1]
enable = {
    'CONFIG_STATIC', 'CONFIG_LFS', 'CONFIG_LONG_OPTS', 'CONFIG_FEATURE_PREFER_APPLETS',
    'CONFIG_ASH', 'CONFIG_SH_IS_ASH', 'CONFIG_ASH_OPTIMIZE_FOR_SIZE', 'CONFIG_ASH_INTERNAL_GLOB',
    'CONFIG_ASH_BASH_COMPAT', 'CONFIG_ASH_TEST', 'CONFIG_ASH_ECHO', 'CONFIG_ASH_PRINTF',
    'CONFIG_TEST', 'CONFIG_TEST1', 'CONFIG_TEST2', 'CONFIG_ECHO', 'CONFIG_PRINTF',
    'CONFIG_TRUE', 'CONFIG_FALSE', 'CONFIG_CAT', 'CONFIG_CP', 'CONFIG_MV', 'CONFIG_RM',
    'CONFIG_MKDIR', 'CONFIG_RMDIR', 'CONFIG_LN', 'CONFIG_LS', 'CONFIG_CHMOD', 'CONFIG_DD',
    'CONFIG_OD', 'CONFIG_CUT', 'CONFIG_TR', 'CONFIG_HEAD', 'CONFIG_TAIL', 'CONFIG_GREP',
    'CONFIG_SED', 'CONFIG_AWK', 'CONFIG_WC', 'CONFIG_STAT', 'CONFIG_SHA256SUM', 'CONFIG_SYNC',
    'CONFIG_SLEEP', 'CONFIG_MOUNT', 'CONFIG_FEATURE_MOUNT_FLAGS', 'CONFIG_UMOUNT', 'CONFIG_DF', 'CONFIG_PS', 'CONFIG_KILL',
    'CONFIG_PIDOF', 'CONFIG_DMESG', 'CONFIG_SETSID', 'CONFIG_REBOOT', 'CONFIG_HALT',
    'CONFIG_IFCONFIG', 'CONFIG_FEATURE_IFCONFIG_STATUS',
    'CONFIG_HTTPD', 'CONFIG_FEATURE_HTTPD_CGI', 'CONFIG_FEATURE_HTTPD_CONFIG_WITH_SCRIPT_INTERPR',
    # BASIC_AUTH is not used (no auth rules), but BusyBox 1.36.1 only restores the
    # index_page it appended to a directory URL when this is compiled in: with CGI
    # alone, httpd truncates urlcopy back at the appended name and then opens the
    # directory path, so "/" answered 404 and "/sub/" answered 200 with no body.
    'CONFIG_FEATURE_HTTPD_BASIC_AUTH',
    'CONFIG_FEATURE_HTTPD_PROXY', 'CONFIG_FEATURE_HTTPD_SET_REMOTE_PORT_TO_ENV',
    'CONFIG_UDHCPD', 'CONFIG_WGET', 'CONFIG_FEATURE_WGET_LONG_OPTIONS', 'CONFIG_NC',
}
disable = {'CONFIG_SH_IS_NONE', 'CONFIG_FEATURE_WGET_STATUSBAR'}
out = []
for line in open(p):
    m = re.match(r'^# (CONFIG_\w+) is not set$', line.strip()) or re.match(r'^(CONFIG_\w+)=', line.strip())
    if m:
        k = m.group(1)
        if k in enable:
            out.append(f'{k}=y\n'); continue
        if k in disable:
            out.append(f'# {k} is not set\n'); continue
    out.append(line)
open(p, 'w').writelines(out)
PY
    yes "" | make -C "$b" CC="$ccwrap" AR="${CROSS}ar" STRIP="${CROSS}strip" oldconfig > /dev/null || true
    make -C "$b" CC="$ccwrap" AR="${CROSS}ar" STRIP="${CROSS}strip" -j"$JOBS" busybox \
        > "$b/build.log" 2>&1 || { tail -n 40 "$b/build.log" >&2; exit 1; }
    "${CROSS}strip" -o "$out" "$b/busybox"
    echo "$stamp" > "$out.stamp"
    echo "recovery-busybox: $(stat -c %s "$out") bytes"
}

build_recovery_initramfs() { # $1 build dir, $2 hub|malta
    local b="$1" mode="$2"
    local sys="$WORK/musl-sysroot" cc="${CROSS}gcc"
    local includes="-nostdinc -isystem $sys/include -isystem $("$cc" -print-file-name=include) -idirafter /usr/mips-linux-gnu/include"
    local dropbear_src="$OUT_DIR/dropbearmulti"
    [ -f "$dropbear_src" ] || dropbear_src="$OUT_DIR/qemu-dropbearmulti"
    [ -f "$dropbear_src" ] || dropbear_src="$HERE/../../payload/bin/dropbearmulti"
    [ -f "$dropbear_src" ] || { echo "Error: dropbearmulti missing (run via docker.sh)" >&2; exit 1; }

    build_recovery_busybox
    # Build recovery HTTP API CGI binary (static MIPS musl)
    "$cc" -Os -ffunction-sections -fdata-sections -Wall -Wextra -Werror \
        $includes -static -no-pie -nostdlib -Wl,--gc-sections \
        -L"$sys/lib" "$sys/lib/crt1.o" \
        "$HERE/initramfs/recovery-api.c" -lc -lgcc -o "$b/recovery-api"
    "${CROSS}strip" "$b/recovery-api"
    # Build mtdflash (strict NOR for Hub; Malta test build also allows phram MTD_RAM)
    local mf_extra=""
    [ "$mode" = malta ] && mf_extra="-DK6_MALTA_TEST"
    "$cc" -Os -ffunction-sections -fdata-sections -Wall -Wextra -Werror \
        $includes $mf_extra -static -no-pie -nostdlib -Wl,--gc-sections \
        -L"$sys/lib" "$sys/lib/crt1.o" \
        "$HERE/tools/mtdflash.c" -lc -lgcc -o "$b/recovery-mtdflash"
    "${CROSS}strip" "$b/recovery-mtdflash"

    cp "$WORK/recovery-busybox" "$b/recovery-busybox"
    cp "$dropbear_src" "$b/recovery-dropbearmulti"
    cp "$HERE/initramfs/recovery-init.sh" "$b/recovery-init.sh"
    cp "$HERE/initramfs/recovery-index.html" "$b/recovery-index.html"
    printf 'root:x:0:0:root:/root:/bin/sh\n' > "$b/recovery-passwd"
    printf 'root:x:0:\n' > "$b/recovery-group"
    printf '/bin/sh\n' > "$b/recovery-shells"

    local list="$b/recovery-initramfs.list"
    cat > "$list" <<'EOF'
dir /bin 0755 0 0
dir /sbin 0755 0 0
dir /usr 0755 0 0
dir /usr/bin 0755 0 0
dir /usr/sbin 0755 0 0
dir /dev 0755 0 0
nod /dev/console 0600 0 0 c 5 1
nod /dev/null 0666 0 0 c 1 3
dir /proc 0755 0 0
dir /sys 0755 0 0
dir /tmp 0755 0 0
dir /etc 0755 0 0
dir /etc/dropbear 0700 0 0
dir /var 0755 0 0
dir /var/run 0755 0 0
dir /root 0700 0 0
dir /root/.ssh 0700 0 0
dir /mnt 0755 0 0
dir /mnt/ro 0755 0 0
dir /www 0755 0 0
dir /www/cgi-bin 0755 0 0
file /init recovery-init.sh 0755 0 0
file /bin/busybox recovery-busybox 0755 0 0
file /sbin/mtdflash recovery-mtdflash 0755 0 0
file /sbin/dropbearmulti recovery-dropbearmulti 0755 0 0
file /www/index.html recovery-index.html 0644 0 0
file /www/cgi-bin/api recovery-api 0755 0 0
file /etc/passwd recovery-passwd 0644 0 0
file /etc/group recovery-group 0644 0 0
file /etc/shells recovery-shells 0644 0 0
EOF
    local a
    for a in sh ash test [ echo printf true false cat cp mv rm mkdir rmdir ln ls chmod dd od cut tr head tail grep sed awk wc stat sha256sum sync sleep mount umount df ps kill pidof dmesg setsid wget nc; do
        echo "slink /bin/$a busybox 0777 0 0" >> "$list"
    done
    for a in ifconfig httpd udhcpd reboot halt; do
        echo "slink /sbin/$a /bin/busybox 0777 0 0" >> "$list"
    done
    echo "slink /sbin/dropbear dropbearmulti 0777 0 0" >> "$list"
    echo "slink /sbin/dropbearkey dropbearmulti 0777 0 0" >> "$list"
    if [ "$mode" = malta ]; then
        printf 'malta\n' > "$b/k6-malta-recovery"
        echo "file /etc/k6-malta-recovery k6-malta-recovery 0444 0 0" >> "$list"
    fi
    echo "recovery userspace: busybox=$(stat -c %s "$b/recovery-busybox")B api=$(stat -c %s "$b/recovery-api")B mtdflash=$(stat -c %s "$b/recovery-mtdflash")B dropbear=$(stat -c %s "$b/recovery-dropbearmulti")B"
}

build_recovery() {
    prepare_source
    local b="$WORK/build-recovery"
    local mk=(make -C "$SRC" O="$b" ARCH=mips CROSS_COMPILE="$CROSS" -j"$JOBS")
    configure "$b" ath79_defconfig -- "$HERE/recovery.config"
    build_recovery_initramfs "$b" hub
    "${mk[@]}" vmlinux.bin dtbs > "$b/build.log" 2>&1 ||
        { grep -n -m 30 -i "error" "$b/build.log" >&2; exit 1; }
    pack_hub_uimage "$b/arch/mips/boot/vmlinux.bin" "$b/arch/mips/boot/dts/qca/$DTS_RECOVERY.dtb" \
        "$b/System.map" "Linux-$KVER-recovery" "$OUT_DIR/harmony-hub-recovery.uImage" "$b/kernel-dtb"
    cp "$b/.config" "$OUT_DIR/harmony-hub-recovery.config"
    cp "$b/System.map" "$OUT_DIR/harmony-hub-recovery.System.map"
    cp "$b/arch/mips/boot/dts/qca/$DTS_RECOVERY.dtb" "$OUT_DIR/$DTS_RECOVERY.dtb"
    local entry size vm
    entry="0x$(awk '$3 == "kernel_entry" { print $1 }' "$b/System.map")"
    size=$(stat -c %s "$OUT_DIR/harmony-hub-recovery.uImage")
    vm=$(stat -c %s "$b/kernel-dtb.bin")
    echo "harmony-hub-recovery.uImage: $size bytes ($(( (size + 1023) / 1024 )) KiB); mtd2 holds $RECOVERY_SLOT ($((RECOVERY_SLOT - size)) free); vmlinux+dtb $vm bytes, entry $entry"
    if [ "$size" -gt "$RECOVERY_SLOT" ]; then
        echo "Error: recovery image exceeds mtd2 ($size > $RECOVERY_SLOT)" >&2
        exit 2
    fi
    echo "FITS Layout R mtd2 (1,728 KiB)"
}

build_malta_recovery() {
    prepare_source
    local b="$WORK/build-malta-recovery"
    local mk=(make -C "$SRC" O="$b" ARCH=mips CROSS_COMPILE="$CROSS" -j"$JOBS")
    mkdir -p "$b"
    # With MODULES=n, Kconfig promotes malta_defconfig's 287 =m entries to =y.
    # Drop them first so vmlinux-malta-recovery.uImage stays well under mtd2 (1,728 KiB).
    sed -n -E 's/^(CONFIG_[A-Z0-9_]+)=m$/# \1 is not set/p' \
        "$SRC/arch/mips/configs/malta_defconfig" > "$b/no-modules.config"
    configure "$b" malta_defconfig "$b/no-modules.config" -- "$HERE/qemu/malta-recovery.config"
    build_recovery_initramfs "$b" malta
    "${mk[@]}" vmlinux > "$b/build.log" 2>&1 ||
        { grep -n -m 30 -i "error" "$b/build.log" >&2; exit 1; }
    cp "$b/vmlinux" "$OUT_DIR/vmlinux-malta-recovery"
    local mload mentry size
    "${CROSS}objcopy" -O binary -R .reginfo -R .notes -R .note -R .comment -R .mdebug \
        -R .note.gnu.build-id -S "$b/vmlinux" "$b/vmlinux.bin"
    xz --format=lzma --lzma1=preset=9e,dict=8MiB -c "$b/vmlinux.bin" > "$b/vmlinux.lzma"
    python3 - "$b/vmlinux.bin" "$b/vmlinux.lzma" <<'EOF'
import os, struct, sys
with open(sys.argv[2], 'r+b') as f:
    f.seek(5)
    f.write(struct.pack('<Q', os.path.getsize(sys.argv[1])))
EOF
    mload="0x$(awk '$3 == "_text" { print $1 }' "$b/System.map")"
    mentry="0x$(awk '$3 == "kernel_entry" { print $1 }' "$b/System.map")"
    mkimage -A mips -O linux -T kernel -C lzma -a "$mload" -e "$mentry" -n "Linux-$KVER-malta-recovery" \
        -d "$b/vmlinux.lzma" "$OUT_DIR/vmlinux-malta-recovery.uImage" > /dev/null
    size=$(stat -c %s "$OUT_DIR/vmlinux-malta-recovery.uImage")
    echo "vmlinux-malta-recovery.uImage: $size bytes; mtd2 holds $RECOVERY_SLOT ($((RECOVERY_SLOT - size)) free)"
    if [ "$size" -gt "$RECOVERY_SLOT" ]; then
        echo "Error: Malta recovery uImage exceeds mtd2 ($size > $RECOVERY_SLOT)" >&2
        exit 2
    fi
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
        "$HERE/sprint1e.config" "$HERE/sprint2.config" "$b/trim.config" ${EXTRA_CONFIG:-}
    local set_dir="$b/data-stage/kernel6/$KVER-harmony-$TAG"
    local mk=(make -C "$SRC" O="$b" ARCH=mips CROSS_COMPILE="$CROSS" -j"$JOBS")
    # Kbuild needs vmlinux for modpost (TRIM_UNUSED_KSYMS). Link once without
    # the finished initramfs, then relink it with the set ID and rescue files.
    build_initramfs "$b"
    "${mk[@]}" vmlinux.bin dtbs modules \
        > "$b/build.log" 2>&1 || { grep -n -m 30 -iE "error|warning: .*lzma" "$b/build.log" >&2; exit 1; }
    build_data "$b"
    grep -n "lzma_wrapper" "$b/build.log" | grep -i warn && { echo "Error: warnings in lzma_wrapper.c" >&2; exit 1; }
    # Package the optional dongle set first: its ID is compiled into /init exactly like
    # MODULE_SET_ID, so usb_port_service.sh only ever loads the set this image was built
    # with. A build without a dongle set leaves the ID empty and the dongle stays off.
    local dongle_dir="$b/data-stage/kernel6-dongle/$KVER-harmony-$TAG"
    local dongle_id="" dongle_pack_id="" core_pack_id=""
    if [ -d "$dongle_dir" ]; then
        fetch_firmware "$dongle_dir"
        package_dongle "$dongle_dir"
        dongle_id="$(cat "$OUT_DIR/$TAG-dongle-id")"
        package_pack "$dongle_dir" dongle "$TAG"
        dongle_pack_id="$(cat "$OUT_DIR/$TAG-dongle-pack-id")"
    fi
    package_modules "$set_dir" "$TAG"
    package_pack "$set_dir" core "$TAG"
    core_pack_id="$(cat "$OUT_DIR/$TAG-core-pack-id")"
    build_initramfs "$b" "$set_dir" "" "$dongle_id" "$dongle_pack_id" "$core_pack_id"
    "${mk[@]}" vmlinux.bin dtbs modules > "$b/final-link.log" 2>&1 ||
        { tail -n 30 "$b/final-link.log" >&2; exit 1; }
    # Initramfs contents cannot change the module payload. Compare the final
    # build, including the out-of-tree drivers, with what the image names.
    cp "$set_dir/SHA256SUMS" "$b/expected-module-sha256"
    build_data "$b"
    (cd "$set_dir" && sha256sum --quiet -c "$b/expected-module-sha256")
    "${CROSS}gcc" "${init_flags[@]}" -Wall -Wextra -Werror -static -nostdlib -no-pie -s \
        -Wl,--build-id=none -I "$SRC/tools/include/nolibc" "$HERE/tools/k6-stage.c" \
        -o "$OUT_DIR/k6-stage"
    build_stage_recovery
    # Module loading and loop attachment use the complete BusyBox 1.37 in the
    # slim root (insmod, losetup); there are no host-built helpers for them.

    # vmlinux.bin + DTB, LZMA like the stock image and Harmony-NG (props 0x6d, 8 MB dictionary,
    # the size in the header: the Atheros U-Boot 1.1.4 decoder reads it), then the uImage
    cat "$b/arch/mips/boot/vmlinux.bin" "$b/arch/mips/boot/dts/qca/$DTS.dtb" > "$b/kernel-dtb.bin"
    xz --format=lzma --lzma1=preset=9e,dict=8MiB${LZMA_EXTRA:-,lc=1,lp=2,pb=2} -c "$b/kernel-dtb.bin" > "$b/kernel-dtb.lzma"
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
    package_stage2 "$OUT_DIR/harmony-hub-$TAG.uImage" "$TAG"

    # Also build the Layout R stage-2 uImage from the exact same kernel & verified packs:
    # drops embedded /rescue/*.ko (mtd2 holds the NCM recovery image) and appends the Layout R DTB.
    cp "$b/expected-module-sha256" "$set_dir/SHA256SUMS"
    build_initramfs "$b" "$set_dir" norescue "$dongle_id" "$dongle_pack_id" "$core_pack_id"
    if grep -q "rescue/load.list" "$b/sprint1c-initramfs.list"; then
        echo "Error: production Layout R (norescue) initramfs must not contain /rescue/load.list" >&2; exit 1
    fi
    "${mk[@]}" vmlinux.bin dtbs > "$b/final-link-layout-r.log" 2>&1 ||
        { tail -n 30 "$b/final-link-layout-r.log" >&2; exit 1; }
    pack_hub_uimage "$b/arch/mips/boot/vmlinux.bin" "$b/arch/mips/boot/dts/qca/$DTS_LAYOUT_R.dtb" \
        "$b/System.map" "Linux-$KVER-$TAG-r" "$OUT_DIR/harmony-hub-$TAG-layout-r.uImage" "$b/kernel-dtb-layout-r"
    cp "$b/arch/mips/boot/dts/qca/$DTS_LAYOUT_R.dtb" "$OUT_DIR/$DTS_LAYOUT_R.$TAG.dtb"
    dtc -I dtb -O dts -o "$OUT_DIR/$DTS_LAYOUT_R.$TAG.decompiled.dts" "$OUT_DIR/$DTS_LAYOUT_R.$TAG.dtb" 2>/dev/null
    local rsize rvm
    rsize=$(stat -c %s "$OUT_DIR/harmony-hub-$TAG-layout-r.uImage")
    rvm=$(stat -c %s "$b/kernel-dtb-layout-r.bin")
    echo "harmony-hub-$TAG-layout-r.uImage (norescue): $rsize bytes ($(( (rsize + 1023) / 1024 )) KiB); vmlinux+dtb $rvm bytes"
    package_stage2 "$OUT_DIR/harmony-hub-$TAG-layout-r.uImage" "$TAG-layout-r"
}

# Collect stripped modules and the normal supplicant, and identify the
# dependency closure for the smaller recovery stack.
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
    python3 - "$st/lib/modules/$rel" "$d" "$b/rescue.list" "$HUB_MODULES" <<'PY'
import os, shutil, sys
root, out, rescue_list, wanted = sys.argv[1:]
deps = {}
for line in open(os.path.join(root, 'modules.dep')):
    mod, _, rest = line.partition(':')
    deps[mod] = rest.split()
byname = {os.path.basename(m)[:-3]: m for m in deps}
order, seen = [], set()
def visit(module, order, seen):
    if module not in seen:
        seen.add(module)
        for dependency in deps[module]:
            visit(dependency, order, seen)
        order.append(module)
# every built module is loaded (request_module cannot work: stock modprobe is 2.6.31's);
# the named ones first, in that order
wanted = wanted.split()
# A8.5: jitterentropy_rng.ko is built (CRYPTO_DRBG selects it) but fails to load here
# and nothing needs it; never ship it in a set.
wanted = [w for w in wanted if w != 'jitterentropy_rng']
byname.pop('jitterentropy_rng', None)
# Size review #6: usb_f_obex.ko is built (USB_G_SERIAL selects it for the recovery
# serial console) but nothing uses it: g_serial looks its functions up by name and
# defaults to CDC ACM (use_obex=false), and no symbol dependency pulls it in.
# Never ship it in a set.
wanted = [w for w in wanted if w != 'usb_f_obex']
byname.pop('usb_f_obex', None)
hub_roots = list(wanted)
wanted += sorted(set(byname) - set(wanted))
for w in wanted:
    if w not in byname:
        sys.exit(f"Error: module {w} was not built")
    visit(byname[w], order, seen)
with open(os.path.join(out, 'load.list'), 'w') as f:
    for m in order:
        name = os.path.basename(m)
        shutil.copy(os.path.join(root, m), os.path.join(out, name))
        f.write(name + '\n')
print('modules: ' + ' '.join(os.path.basename(m) for m in order))
# Sprint 2: the dongle drivers (USB Ethernet, storage, MT76 Wi-Fi, btusb) form a second
# set the hub boots without. /init never loads it; userland services load it after stock
# init is up (btusb only after hci0 exists, so the dongle can never claim hal's adapter).
dongle_roots = ('r8152', 'asix', 'ax88179_178a', 'cdc_ether', 'cdc_ncm', 'usb-storage',
                'vfat', 'ext4', 'sd_mod', 'mt76x0u', 'mt76x2u', 'rtw88_8822bu', 'btusb')
# a module shared with the boot drivers (mac80211 for ath9k, usbcore for ci_hdrc)
# stays in the core set: core networking must never depend on the dongle set
core_order, cseen = [], set()
for w in list(hub_roots) + ['ath9k', 'hci_uart']:
    if w in byname:
        visit(byname[w], core_order, cseen)
dongle_order, dseen = [], set()
for w in dongle_roots:
    if w in byname:
        visit(byname[w], dongle_order, dseen)
dongle = [m for m in dongle_order if m not in set(core_order)]
# fixpoint: a core-set module whose dependency moved to the dongle set would fail
# finit_module at boot (seen: ax88796b/fixed_phy/of_mdio/mdio_devres/r8153_ecm).
# Move such modules too, unless they are boot roots.
changed = True
while changed:
    changed = False
    for m in list(order):
        if m in dongle or os.path.basename(m)[:-3] in hub_roots:
            continue
        if any(d in dongle for d in deps[m]):
            dongle.append(m)
            changed = True
if dongle:
    ddir = os.path.normpath(os.path.join(out, '..', '..', 'kernel6-dongle', os.path.basename(out)))
    os.makedirs(ddir)
    with open(os.path.join(ddir, 'load.list'), 'w') as f:
        for m in dongle:
            name = os.path.basename(m)
            shutil.copy(os.path.join(root, m), os.path.join(ddir, name))
            f.write(name + '\n')
    order = [m for m in order if m not in set(dongle)]
    # rewrite the core load.list and remove the dongle files from the core set
    with open(os.path.join(out, 'load.list'), 'w') as f:
        for m in order:
            f.write(os.path.basename(m) + '\n')
    for m in dongle:
        os.unlink(os.path.join(out, os.path.basename(m)))
    with open(os.path.join(ddir, 'dongle.dep'), 'w') as f:
        dset = set(dongle)
        for m in dongle:
            ds = [os.path.basename(d) for d in deps[m] if d in dset]
            f.write(os.path.basename(m) + ': ' + ' '.join(ds) + '\n')
    print('dongle modules: ' + ' '.join(os.path.basename(m) for m in dongle))
recovery, seen = [], set()
# ath9k's symbol dependencies do not include the crypto templates requested
# by name at association time. Include AES/CCMP and management frame CMAC.
for module in ('cryptomgr', 'aes_generic', 'ctr', 'ccm', 'cmac', 'ath9k'):
    visit(byname[module], recovery, seen)
with open(rescue_list, 'w') as file:
    file.writelines(os.path.basename(module) + '\n' for module in recovery)
PY
    cp "$WORK/sprint1c-wpa_supplicant" "$d/wpa_supplicant"
}

# load order roots, then every other module; dependencies first. g_serial looks its functions up
# by name (usb_f_acm, usb_f_obex, usb_f_serial: no symbol dependency), so they go before it.
HUB_MODULES="overlay phy-ath79-usb ci_hdrc_usb2 gadgetfs harmony_pimento evdev harmony_cc2544 harmony_i2s"

build_malta() {
    prepare_source
    local variant="${1:-}" output="$OUT_DIR/vmlinux-malta"
    local b="$WORK/build-malta" dir="$WORK/build-malta/module-set" ble_dir="$WORK/build-malta/ble-module-set"
    local mk=(make -C "$SRC" O="$b" ARCH=mips CROSS_COMPILE="$CROSS" -j"$JOBS")
    configure "$b" malta_defconfig "$HERE/qemu/malta-test.config"
    build_initramfs "$b"
    "${mk[@]}" vmlinux modules \
        > "$b/build.log" 2>&1 || { grep -n -m 30 -i "error" "$b/build.log" >&2; exit 1; }
    # Same selection as the Hub's recovery set: the Wi-Fi driver (hwsim for ath9k) with its
    # dependency closure, plus the CCMP crypto templates requested by name at association.
    # The Hub's harmony_pimento.c, unchanged, with a stand-in for the AR9330 GPIOs
    # (qemu/pimento/), so qemu_test.sh night drives the real driver's sysfs files.
    local ps="$b/pimento-src"
    rm -rf "$ps" && mkdir -p "$ps"
    cp "$HERE/qemu/pimento/Makefile" "$HERE/qemu/pimento/harmony_pimento_qemu.c" \
       "$HERE/drivers/harmony_pimento.c" "$HERE/drivers/harmony_pimento_policy.h" "$ps/"
    "${mk[@]}" M="$ps" MO="$b/pimento-ko" modules \
        > "$b/pimento.log" 2>&1 || { tail -n 30 "$b/pimento.log" >&2; exit 1; }
    local st="$b/module-stage" rel
    rel="$(cat "$b/include/config/kernel.release")"
    rm -rf "$st" "$dir" "$ble_dir" && mkdir -p "$dir" "$ble_dir"
    "${mk[@]}" INSTALL_MOD_PATH="$st" INSTALL_MOD_STRIP=1 DEPMOD=true modules_install > /dev/null
    depmod -b "$st" "$rel"
    python3 - "$st/lib/modules/$rel" "$dir" "$ble_dir" <<'EOF'
import os, shutil, sys
root, wifi_out, ble_out = sys.argv[1:]
deps = {}
for line in open(os.path.join(root, 'modules.dep')):
    mod, _, rest = line.partition(':')
    deps[mod] = rest.split()
byname = {os.path.basename(m)[:-3]: m for m in deps}
def stage_modules(out, modules, required):
    order, seen = [], set()
    def visit(module):
        if module not in seen:
            seen.add(module)
            for dependency in deps[module]:
                visit(dependency)
            order.append(module)
    for module in modules:
        if module in byname:
            visit(byname[module])
    names = [os.path.basename(m) for m in order]
    for module in required:
        if module not in names:
            sys.exit(f'Error: {module} is not a module in the QEMU kernel')
    for m in order:
        shutil.copy(os.path.join(root, m), out)
    with open(os.path.join(out, 'load.list'), 'w') as f:
        f.writelines(n + '\n' for n in names)
    print(os.path.basename(out) + ': ' + ' '.join(names))

stage_modules(wifi_out, ('cryptomgr', 'aes_generic', 'ctr', 'ccm', 'cmac', 'mac80211_hwsim', 'bridge'),
              ('cfg80211.ko', 'mac80211.ko', 'mac80211_hwsim.ko'))
stage_modules(ble_out, ('bluetooth', 'hci_vhci'), ('bluetooth.ko', 'hci_vhci.ko'))
EOF
    # The BLE fixture isn't part of the recovery or one-slot flash payload.
    tar -C "$ble_dir" --owner=0 --group=0 --numeric-owner --mtime="@$SOURCE_DATE_EPOCH" --sort=name \
        -cf "$OUT_DIR/qemu-ble-modules.tar" .
    # Extra modules for the step-1 Matter plumbing proof (zram + USB storage). They are
    # test-fixture only: the production Hub loads these from its core/dongle sets.
    python3 - "$st/lib/modules/$rel" "$OUT_DIR/qemu-test-modules" <<'MATTER_TEST_MODULES_PY'
import os, shutil, sys
root, out = sys.argv[1:]
deps = {}
for line in open(os.path.join(root, 'modules.dep')):
    mod, _, rest = line.partition(':')
    deps[mod] = rest.split()
byname = {os.path.basename(m)[:-3]: m for m in deps}
want = ('zram', 'zsmalloc', 'lz4_compress', 'lz4_decompress', 'usb-storage', 'usbcore',
        'usb-common', 'ehci-hcd', 'ohci-hcd', 'uhci-hcd', 'scsi_mod', 'scsi_common',
        'sd_mod', 'ext4', 'jbd2', 'mbcache', 'crc16', 'fat', 'vfat', 'nls_base',
        'nls_cp437', 'nls_iso8859_1', 'pcnet32')
order, seen = [], set()
def visit(name):
    if name in seen or name not in byname:
        return
    seen.add(name)
    for d in deps[byname[name]]:
        visit(os.path.basename(d)[:-3])
    order.append(name)
for w in want:
    if w in byname:
        visit(w)
os.makedirs(out, exist_ok=True)
for name in order:
    shutil.copy(os.path.join(root, byname[name]), os.path.join(out, os.path.basename(byname[name])))
with open(os.path.join(out, 'load.list'), 'w') as f:
    for name in order:
        f.write(os.path.basename(byname[name]) + '\n')
print('test modules: ' + ' '.join(os.path.basename(byname[n]) for n in order))
MATTER_TEST_MODULES_PY
    cp "$WORK/sprint1c-wpa_supplicant" "$dir/wpa_supplicant"
    cp "$dir/load.list" "$b/rescue.list"
    # Loaded by /init like the Hub's modules, after the rescue list was taken (the embedded
    # recovery set stays the Wi-Fi stack alone).
    for module in harmony_pimento_qemu harmony_pimento; do
        "${CROSS}strip" --strip-debug -o "$dir/$module.ko" "$b/pimento-ko/$module.ko"
        echo "$module.ko" >> "$dir/load.list"
    done
    package_modules "$dir" qemu
    package_pack "$dir" core qemu
    if [ "$variant" = cut ]; then output="$OUT_DIR/vmlinux-malta-migration-cut"; fi
    if [ "$variant" = norescue ]; then output="$OUT_DIR/vmlinux-malta-norescue"; fi
    build_initramfs "$b" "$dir" "$variant" "" "" "$(cat "$OUT_DIR/qemu-core-pack-id")"
    if [ "$variant" = norescue ] && grep -q "rescue/load.list" "$b/sprint1c-initramfs.list"; then
        echo "Error: Malta norescue initramfs must not contain /rescue/load.list" >&2; exit 1
    fi
    "${mk[@]}" vmlinux \
        > "$b/build.log" 2>&1 || { grep -n -m 30 -i "error" "$b/build.log" >&2; exit 1; }
    cp "$b/vmlinux" "$output"
    echo "${output##*/}: $(stat -c %s "$output") bytes"
    if [ -z "$variant" ]; then
        "${CROSS}gcc" "${init_flags[@]}" -Wall -Wextra -Werror -static -nostdlib -no-pie -s \
            -Wl,--build-id=none -I "$SRC/tools/include/nolibc" "$HERE/qemu/k6-xattr-check.c" \
            -o "$OUT_DIR/qemu-xattr-check"
        local mload mentry
        "${CROSS}objcopy" -O binary -R .reginfo -R .notes -R .note -R .comment -R .mdebug \
            -R .note.gnu.build-id -S "$b/vmlinux" "$b/vmlinux.bin"
        xz --format=lzma --lzma1=preset=9e,dict=8MiB -c "$b/vmlinux.bin" > "$b/vmlinux.lzma"
        python3 - "$b/vmlinux.bin" "$b/vmlinux.lzma" <<'EOF'
import os, struct, sys
with open(sys.argv[2], 'r+b') as f:
    f.seek(5)
    f.write(struct.pack('<Q', os.path.getsize(sys.argv[1])))
EOF
        mload="0x$(awk '$3 == "_text" { print $1 }' "$b/System.map")"
        mentry="0x$(awk '$3 == "kernel_entry" { print $1 }' "$b/System.map")"
        mkimage -A mips -O linux -T kernel -C lzma -a "$mload" -e "$mentry" -n "Linux-$KVER-malta" \
            -d "$b/vmlinux.lzma" "$OUT_DIR/vmlinux-malta.uImage" > /dev/null
        package_stage2 "$OUT_DIR/vmlinux-malta.uImage" qemu
    fi
}

build_busybox() {
    local tar="$DL/busybox-$BBVER.tar.bz2" b="$WORK/busybox-$BBVER"
    fetch "$BBURL" "$tar" "$BBSHA256"
    rm -rf "$b" && mkdir -p "$b" && tar -xjf "$tar" -C "$b" --strip-components=1
    make -C "$b" CROSS_COMPILE="$CROSS" defconfig > /dev/null
    # static; tc does not build against Linux >= 6.8 headers (CBQ removed), not needed here.
    # The Matter plumbing QEMU gate also needs IPv6 addresses/routes and the
    # swap/loop applets the complete BusyBox 1.37 in the slim root carries in production.
    sed -i -e 's/^# CONFIG_STATIC is not set/CONFIG_STATIC=y/' -e 's/^CONFIG_TC=y/# CONFIG_TC is not set/' \
        -e 's/^# CONFIG_FEATURE_IPV6 is not set/CONFIG_FEATURE_IPV6=y/' \
        -e 's/^# CONFIG_IPADDR is not set/CONFIG_IPADDR=y/' \
        -e 's/^# CONFIG_IPLINK is not set/CONFIG_IPLINK=y/' \
        -e 's/^# CONFIG_IPROUTE is not set/CONFIG_IPROUTE=y/' \
        -e 's/^# CONFIG_MKSWAP is not set/CONFIG_MKSWAP=y/' \
        -e 's/^# CONFIG_SWAPON is not set/CONFIG_SWAPON=y/' \
        -e 's/^# CONFIG_SWAPOFF is not set/CONFIG_SWAPOFF=y/' \
        -e 's/^# CONFIG_FEATURE_SWAPON_PRI is not set/CONFIG_FEATURE_SWAPON_PRI=y/' \
        -e 's/^# CONFIG_BLKID is not set/CONFIG_BLKID=y/' \
        -e 's/^# CONFIG_FEATURE_BLKID_TYPE is not set/CONFIG_FEATURE_BLKID_TYPE=y/' \
        -e 's/^# CONFIG_VOLUMEID is not set/CONFIG_VOLUMEID=y/' \
        -e 's/^# CONFIG_FEATURE_VOLUMEID_LINUXSWAP is not set/CONFIG_FEATURE_VOLUMEID_LINUXSWAP=y/' \
        -e 's/^# CONFIG_MOUNT is not set/CONFIG_MOUNT=y/' \
        -e 's/^# CONFIG_FEATURE_MOUNT_FLAGS is not set/CONFIG_FEATURE_MOUNT_FLAGS=y/' \
        -e 's/^# CONFIG_UMOUNT is not set/CONFIG_UMOUNT=y/' \
        -e 's/^# CONFIG_ROUTE is not set/CONFIG_ROUTE=y/' \
        "$b/.config"
    make -C "$b" CROSS_COMPILE="$CROSS" oldconfig < /dev/null > /dev/null
    # VOLUMEID=y above makes oldconfig default every filesystem driver on;
    # the matter gate needs only the swap signature. Turning the rest off
    # keeps the test busybox (embedded in vmlinux-malta's initramfs) lean.
    sed -i \
        -e 's/^CONFIG_FEATURE_VOLUMEID_\(BCACHE\|BTRFS\|CRAMFS\|EROFS\|EXFAT\|EXT\|F2FS\|FAT\|HFS\|ISO9660\|JFS\|LFS\|LINUXRAID\|LUKS\|MINIX\|NILFS\|NTFS\|OCFS2\|REISERFS\|ROMFS\|SQUASHFS\|SYSV\|UBIFS\|UDF\|XFS\)=y/# CONFIG_FEATURE_VOLUMEID_\1 is not set/' \
        "$b/.config"
    make -C "$b" CROSS_COMPILE="$CROSS" oldconfig < /dev/null > /dev/null
    make -C "$b" CROSS_COMPILE="$CROSS" -j"$JOBS" busybox > "$b/build.log" 2>&1 \
        || { tail -30 "$b/build.log" >&2; exit 1; }
    cp "$b/busybox" "$OUT_DIR/busybox-mips-static"
    file "$OUT_DIR/busybox-mips-static"
}

case "${1:-all}" in
    hub) build_supplicant; build_hub; build_mtdflash ;;
    loader|trampoline) build_loader ;;
    recovery) build_recovery ;;
    malta) build_supplicant; build_malta ;;
    malta-loader) build_malta_loader ;;
    malta-recovery) build_malta_recovery ;;
    malta-cut) build_supplicant; build_malta cut ;;
    malta-norescue) build_supplicant; build_malta norescue ;;
    busybox) build_busybox ;;
    mtdflash) build_mtdflash ;;
    stage-recovery) build_stage_recovery ;;
    slim-root) bash "$HERE/tools/build-slim-root.sh" ;;
    supplicant) build_supplicant ;;
    qemu-ap) build_supplicant ap ;;
    layout-r) build_supplicant; build_hub; build_loader; build_recovery; build_mtdflash; build_malta; build_malta norescue; build_malta_loader; build_malta_recovery; build_busybox ;;
    all) build_supplicant; build_hub; build_loader; build_recovery; build_malta; build_malta norescue; build_malta_loader; build_malta_recovery; build_busybox; build_mtdflash ;;
    *) echo "usage: $0 hub|loader|trampoline|recovery|malta|malta-loader|malta-recovery|malta-cut|malta-norescue|busybox|mtdflash|stage-recovery|slim-root|supplicant|qemu-ap|layout-r|all" >&2; exit 1 ;;
esac
