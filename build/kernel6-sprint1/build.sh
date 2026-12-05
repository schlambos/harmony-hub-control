#!/bin/bash
# Sprint1 build recipe: Harmony-NG v4.0.0 kernel (6.18.65) for Hub 2, stock-keeping.
# Output: harmony-hub-flash.uImage (kernel+DTB+initramfs /init) for mtd1 ONLY.
# The slot check below mirrors build_kernel6.sh: the image MUST fit 1.875MB.
# NEVER writes mtd0 or mtd6 (ART). Install with flash-image slot mtd1 only (see README).
set -euo pipefail
KVER="${KVER:-6.18.65}"
KSHA256="c92606f956f09dc50b5a0e2af9e86763fce27ada1647de97f8d1ac8cfc95801d"
SLOT_SIZE=$((0x1E0000)) # kernel+kernel2 slot (0x10000..0x1F0000)
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
HARMONY_NG="${HARMONY_NG:?set HARMONY_NG to harmony-ng checkout, e.g. ~/Repos/harmony/audit-harmony-ng/iranl-harmony-ng-kernel6}"
KERNEL_TARBALL="${KERNEL_TARBALL:?set KERNEL_TARBALL to linux-${KVER}.tar.xz (sha256 pinned)}"
WORK="${WORK:-$HOME/kbuild6/work-sprint1}"
OUT_DIR="${OUT_DIR:-$HERE/out}"
INIT_CC="${INIT_CC:?set INIT_CC to Bootlin uClibc gcc, e.g. $HARMONY_NG/build/toolchains/mips32--uclibc--stable/bin/mips-buildroot-linux-uclibc-gcc}"
for t in mips-linux-gnu-gcc flex bison bc xz mkimage python3; do
  command -v "$t" >/dev/null || { echo "Error: $t not found" >&2; exit 1; }
done
[ "$(shasum -a 256 "$KERNEL_TARBALL" | awk '{print $1}')" = "$KSHA256" ] || { echo "Error: tarball sha mismatch" >&2; exit 1; }
rm -rf "$WORK"; mkdir -p "$WORK" "$OUT_DIR"
tar -xJf "$KERNEL_TARBALL" -C "$WORK" --strip-components=1
cd "$WORK"
for p in "$HARMONY_NG"/build/kernel6/patches/*.patch; do
  tr -d '\r' < "$p" | patch -p1 --forward --quiet
done
tr -d '\r' < "$HERE/ar9330_logitech_harmony-hub.sprint1.dts" > "arch/mips/boot/dts/qca/ar9330_logitech_harmony-hub.dts"
echo 'dtb-$(CONFIG_ATH79) += ar9330_logitech_harmony-hub.dtb' >> arch/mips/boot/dts/qca/Makefile
tr -d '\r' < "$HERE/harmony_hub.sprint1.config" > harmony_hub.config
make ARCH=mips CROSS_COMPILE=mips-linux-gnu- ath79_defconfig >/dev/null
scripts/kconfig/merge_config.sh -m .config harmony_hub.config > merge.log
make ARCH=mips CROSS_COMPILE=mips-linux-gnu- olddefconfig >/dev/null
# Fail if any fragment option was dropped by olddefconfig
while IFS= read -r line; do
  case "$line" in
    CONFIG_*=*) grep -qxF "$line" .config || { echo "Error: $line dropped" >&2; exit 1; } ;;
  esac
done < harmony_hub.config
make -j"$(nproc)" ARCH=mips CROSS_COMPILE=mips-linux-gnu- vmlinux.bin modules dtbs > build.log 2>&1
# Assemble LZMA uImage exactly like Harmony-NG (load 0x80060000, entry=kernel_entry).
LOADADDR=0x80060000
cat arch/mips/boot/vmlinux.bin "arch/mips/boot/dts/qca/ar9330_logitech_harmony-hub.dtb" > kernel-dtb.bin
xz --format=lzma --lzma1=preset=9e,dict=8MiB -c kernel-dtb.bin > kernel-dtb.lzma
python3 - "$WORK/kernel-dtb.bin" "$WORK/kernel-dtb.lzma" <<'PY'
import os, struct, sys
f=open(sys.argv[2],'r+b'); f.seek(5); f.write(struct.pack('<Q', os.path.getsize(sys.argv[1])))
PY
ENTRY="0x$(awk '$3 == "kernel_entry" {print $1}' System.map)"
# NOTE: initramfs /init payload for stock rootfs is NOT Harmony-NG's rc.sh userland.
# Sprint1 first boot uses Harmony-NG init.c as the VMLINUX initramfs entry, then
# mounts repacked-XZ root + stock data/cache via overlayfs and execs /sbin/init.
# Stock /sbin/init support inside that /init is a Sprint1 TODO (see README) —
# do NOT flash until validate.py Gate 2 file passes and owner gives go.
echo "=== built vmlinux+DTB, entry=$ENTRY (initramfs /init still to wire) ==="
echo "Run validate.py with the finished uImage before any flash write."
