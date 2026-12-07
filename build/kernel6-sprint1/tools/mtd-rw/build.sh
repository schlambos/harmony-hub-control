#!/bin/bash
# Build tools/mtd-rw for one exact kernel. Linux host only: run it through docker.sh after
# build.sh has prepared $WORK/linux-6.18.65.
#
#   tools/mtd-rw/build.sh hub   UIMAGE CONFIG SYSTEM_MAP OUT_DIR
#       The installed kernel (ce123215): the expected code comes from UIMAGE itself; the
#       module is compiled in a fresh tree with CONFIG, which olddefconfig must not change.
#   tools/mtd-rw/build.sh malta OUT_DIR [CORRUPT_SYMBOL]
#       QEMU test build against $WORK/build-malta (build.sh malta), optionally with one
#       expected byte flipped to prove the module refuses to load.
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
WORK="${WORK:-/work}"
SRC="$WORK/linux-6.18.65"
CROSS=mips-linux-gnu-
export KBUILD_BUILD_USER=harmony KBUILD_BUILD_HOST=k6s1c KBUILD_BUILD_VERSION=1
export KBUILD_BUILD_TIMESTAMP='Sat Dec  5 00:00:00 UTC 2026'

module() {  # tree, kernel-check.h, out dir, name
    local tree="$1" check="$2" out="$3" name="$4" mod="$WORK/mtd-rw-$4"
    rm -rf "$mod" && mkdir -p "$mod"
    cp "$HERE/mtd-rw.c" "$HERE/Kbuild" "$mod/"
    cp "$check" "$mod/kernel-check.h"
    make -C "$SRC" O="$tree" ARCH=mips CROSS_COMPILE="$CROSS" M="$mod" modules > "$mod/build.log" 2>&1 ||
        { tail -n 30 "$mod/build.log" >&2; exit 1; }
    "${CROSS}strip" --strip-debug -o "$out/$name.ko" "$mod/mtd-rw.ko"
    cp "$check" "$out/$name.kernel-check.h"
}

case "${1:-}" in
hub)
    [ $# -eq 5 ] || { echo "usage: $0 hub UIMAGE CONFIG SYSTEM_MAP OUT_DIR" >&2; exit 2; }
    image="$2" config="$3" map="$4" out="$5" tree="$WORK/build-ce123215"
    mkdir -p "$out"
    md5=$(md5sum < "$image" | cut -c1-32)
    # uImage: 64-byte header (load address at byte 16), LZMA payload = vmlinux.bin + DTB
    base=$(python3 -c 'import struct,sys; print(hex(struct.unpack(">I", open(sys.argv[1],"rb").read()[16:20])[0]))' "$image")
    tail -c +65 "$image" | xz --format=lzma -dc > "$out/ce123215-vmlinux-dtb.bin"
    text=$(awk '$3 == "_text" { print "0x" $1 }' "$map")
    [ "$((text))" = "$((base))" ] || { echo "_text $text != load address $base" >&2; exit 1; }
    rm -rf "$tree" && mkdir -p "$tree"
    cp "$config" "$tree/.config"
    make -C "$SRC" O="$tree" ARCH=mips CROSS_COMPILE="$CROSS" olddefconfig > "$tree/olddefconfig.log" 2>&1
    cmp "$config" "$tree/.config" || { echo "olddefconfig changed the ce123215 config" >&2; exit 1; }
    make -C "$SRC" O="$tree" ARCH=mips CROSS_COMPILE="$CROSS" -j"$(nproc)" modules_prepare \
        > "$tree/prepare.log" 2>&1 || { tail -n 30 "$tree/prepare.log" >&2; exit 1; }
    # Module.symvers for modpost: exactly the symbols the installed kernel exports
    awk '$3 ~ /^__ksymtab_/ { sub(/^__ksymtab_/, "", $3); printf "0x00000000\t%s\tvmlinux\tEXPORT_SYMBOL\t\n", $3 }' \
        "$map" > "$tree/Module.symvers"
    python3 "$HERE/gen-kernel-check.py" --image "ce123215 (uImage MD5 $md5)" \
        --raw "$out/ce123215-vmlinux-dtb.bin" --base "$base" --system-map "$map" > "$out/kernel-check.h"
    module "$tree" "$out/kernel-check.h" "$out" mtd-rw-ce123215
    ;;
malta)
    [ $# -ge 2 ] || { echo "usage: $0 malta OUT_DIR [CORRUPT_SYMBOL]" >&2; exit 2; }
    out="$2" corrupt="${3:-}" tree="$WORK/build-malta" name=mtd-rw-malta
    mkdir -p "$out"
    "${CROSS}objcopy" -O binary "$tree/vmlinux" "$out/malta-vmlinux.bin"
    base=$("${CROSS}readelf" -lW "$tree/vmlinux" | awk '$1 == "LOAD" { print $3; exit }')
    extra=()
    if [ -n "$corrupt" ]; then extra=(--corrupt "$corrupt"); name=mtd-rw-malta-corrupt; fi
    python3 "$HERE/gen-kernel-check.py" --image "QEMU malta test kernel" --raw "$out/malta-vmlinux.bin" \
        --base "$base" --system-map "$tree/System.map" "${extra[@]}" > "$out/$name.h"
    module "$tree" "$out/$name.h" "$out" "$name"
    ;;
*) echo "usage: $0 hub|malta ..." >&2; exit 2 ;;
esac
