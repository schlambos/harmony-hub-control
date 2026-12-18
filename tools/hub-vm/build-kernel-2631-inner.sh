#!/bin/sh
# hub-vm 2.6.31 kernel build, inner half: runs on an x86_64 Linux host with
# the pinned Bootlin mips32--uclibc--stable-2017.05 toolchain (GCC 5.4.0)
# directly or inside the Dockerfile.2631 container via build-kernel.sh.
set -eu

TOOLCHAIN_NAME=mips32--uclibc--stable-2017.05-toolchains-1-1
TOOLCHAIN_URL="https://toolchains.bootlin.com/downloads/releases/toolchains/mips32/tarballs/$TOOLCHAIN_NAME.tar.bz2"
TOOLCHAIN_SHA256=a75aeb0f82eaeaf1989a7dfdf80219486b5ed1470c29c6f253fbcf824922c29f
GCC_VERSION=5.4.0
CROSS=mips-buildroot-linux-uclibc-

KERNEL_ZIP=Harmony.hub.4.3.48.mips-linux-2.6.31.tar.zip
KERNEL_URL="https://opensource.logitech.com/wiki/harmony/$KERNEL_ZIP"
KERNEL_SHA256=e2a0bed81faaa459934bae21da0794e570a40aefc391fb0b76703935ad328113

HERE="${HUBVM_DIR:?HUBVM_DIR not set (run via build-kernel.sh)}"
REPO_ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)
ROOTFS="${STOCK_ROOTFS_DIR:?STOCK_ROOTFS_DIR not set (run via build-kernel.sh)}"
CACHE="${HUBVM_CACHE:-$HOME/.cache/hubvm}"
DL="$CACHE/dl"
WORK="${HUBVM_WORK:-$CACHE/work-2631}"
TCDIR="$WORK/toolchains"
SRC="$WORK/mips-linux-2.6.31"
OUT="$HERE/out"
JOBS="${JOBS:-$(nproc)}"
STOCK_CONFIG="$REPO_ROOT/third_party/linux-2.6.31-harmony/harmony-hub-4.15.600.config"

# Reproducible build identity.
export SOURCE_DATE_EPOCH="${SOURCE_DATE_EPOCH:-1796428800}"
export KBUILD_BUILD_TIMESTAMP="$(LC_ALL=C date -u -d "@$SOURCE_DATE_EPOCH")"
export KBUILD_BUILD_USER=hubvm KBUILD_BUILD_HOST=hubvm KBUILD_BUILD_VERSION=1
export LC_ALL=C

for t in bzip2 curl make patch perl python3 sha256sum unzip; do
    command -v "$t" >/dev/null || { echo "Error: $t not found (use build-kernel.sh / Docker)" >&2; exit 1; }
done
[ -f "$ROOTFS/bin/busybox" ] || { echo "Error: $ROOTFS/bin/busybox missing" >&2; exit 1; }
[ -f "$STOCK_CONFIG" ] || { echo "Error: $STOCK_CONFIG missing" >&2; exit 1; }

mkdir -p "$DL" "$WORK" "$TCDIR" "$OUT"

fetch_pinned() { # url dest sha256 [local_candidates...]
    _url=$1 _dest=$2 _sha=$3
    shift 3
    if [ ! -f "$_dest" ]; then
        for _cand in "$@"; do
            [ -n "$_cand" ] && [ -f "$_cand" ] || continue
            if echo "$_sha  $_cand" | sha256sum -c --quiet - 2>/dev/null; then
                cp "$_cand" "$_dest.part" && mv "$_dest.part" "$_dest"
                break
            fi
        done
    fi
    if [ ! -f "$_dest" ]; then
        curl -fsSL -o "$_dest.part" "$_url" && mv "$_dest.part" "$_dest"
    fi
    echo "$_sha  $_dest" | sha256sum -c --quiet - || { echo "Error: $_dest does not match SHA-256 $_sha" >&2; exit 1; }
}

TC_TAR="$DL/$TOOLCHAIN_NAME.tar.bz2"
fetch_pinned "$TOOLCHAIN_URL" "$TC_TAR" "$TOOLCHAIN_SHA256" \
    "${HUBVM_TOOLCHAIN_TAR:-}" \
    "$REPO_ROOT/build/toolchains/$TOOLCHAIN_NAME.tar.bz2" \
    "$REPO_ROOT/build/toolchains/ci-cache/toolchains/$TOOLCHAIN_NAME.tar.bz2" \
    "$REPO_ROOT/../wt-matter-usb-plumbing/build/toolchains/ci-cache/toolchains/$TOOLCHAIN_NAME.tar.bz2"

KZIP="$DL/$KERNEL_ZIP"
fetch_pinned "$KERNEL_URL" "$KZIP" "$KERNEL_SHA256" \
    "${HUBVM_KERNEL_ZIP:-}" \
    "$REPO_ROOT/../release-2.6.0-rc4-CANCELLED-d2b50085/final/$KERNEL_ZIP" \
    "$REPO_ROOT/../release-2.6.0-rc3/extra/$KERNEL_ZIP" \
    "$REPO_ROOT/../release-2.6.0-rc2/extra/$KERNEL_ZIP" \
    "$REPO_ROOT/../release-2.5.0-53f7bbd-extra/$KERNEL_ZIP"

if [ ! -x "$TCDIR/mips32--uclibc--stable/bin/${CROSS}gcc" ]; then
    rm -rf "$TCDIR/mips32--uclibc--stable"
    tar -C "$TCDIR" -xjf "$TC_TAR"
fi
export PATH="$TCDIR/mips32--uclibc--stable/bin:$PATH"
gccv="$("${CROSS}gcc" -dumpversion)"
[ "$gccv" = "$GCC_VERSION" ] || { echo "Error: ${CROSS}gcc is $gccv, pinned $GCC_VERSION" >&2; exit 1; }

# Unpack and patch once per config/patch stamp.
STAMP=$(sha256sum "$STOCK_CONFIG" "$HERE/hubvm-2631.config" "$HERE"/patches-2631/*.patch | sha256sum | cut -c1-16)
if [ "$(cat "$SRC/.hubvm-prepared" 2>/dev/null)" != "$STAMP" ]; then
    rm -rf "$SRC"
    mkdir -p "$WORK"
    unzip -q "$KZIP" mips-linux-2.6.31.tar -d "$WORK"
    tar -C "$WORK" -xf "$WORK/mips-linux-2.6.31.tar"
    rm -f "$WORK/mips-linux-2.6.31.tar"

    # Build-system fixes shared with build/build_usb_eth_asix.sh for GCC 5 + modern Perl.
    cp "$SRC/include/linux/compiler-gcc4.h" "$SRC/include/linux/compiler-gcc5.h"
    sed -i 's/defined(@\([a-z_]*\))/(@\1)/g' "$SRC/kernel/timeconst.pl"
    find "$SRC/arch/mips" \( -name Makefile -o -name Kbuild \) -exec sed -i 's/-Werror//g' {} +
    sed -i \
        -e 's|^void clear_page(void \*page) __attribute__((alias("clear_page_array")));|asm(".globl clear_page\\n.set clear_page, clear_page_array");|' \
        -e 's|^void copy_page(void \*to, void \*from) __attribute__((alias("copy_page_array")));|asm(".globl copy_page\\n.set copy_page, copy_page_array");|' \
        "$SRC/arch/mips/mm/page.c"
    grep -q 'asm(".globl clear_page' "$SRC/arch/mips/mm/page.c"
    grep -q 'asm(".globl copy_page' "$SRC/arch/mips/mm/page.c"

    for p in "$HERE"/patches-2631/*.patch; do
        patch -d "$SRC" -p1 --forward --quiet < "$p" \
            || { echo "Error: patch $p does not apply to Linux 2.6.31" >&2; exit 1; }
    done
    echo "$STAMP" > "$SRC/.hubvm-prepared"
fi

# --- initramfs: stock BusyBox + uClibc loader/libs, static /dev, pivot, stubs ---
STAGE="$WORK/initramfs-root"
rm -rf "$STAGE"
mkdir -p "$STAGE/bin" "$STAGE/lib" "$STAGE/hubvm-stubs"
cp -L "$ROOTFS/bin/busybox" "$STAGE/bin/busybox"
chmod 755 "$STAGE/bin/busybox"
for lib in ld-uClibc.so.0 libc.so.0 libcrypt.so.0 libdl.so.0 libgcc_s.so.1 libm.so.0 \
           libnsl.so.0 libpthread.so.0 libresolv.so.0 librt.so.0 libutil.so.0; do
    if [ -e "$ROOTFS/lib/$lib" ]; then
        cp -L "$ROOTFS/lib/$lib" "$STAGE/lib/$lib"
        chmod 755 "$STAGE/lib/$lib"
    fi
done
"${CROSS}gcc" -static -O2 -Wall -o "$STAGE/pivot" "$HERE/pivot.c"
chmod 755 "$STAGE/pivot"
for stub in hal hcitool codex_hal_ltcp udhcpc.script; do
    cp "$HERE/stubs/$stub" "$STAGE/hubvm-stubs/$stub"
    chmod 755 "$STAGE/hubvm-stubs/$stub"
done
find "$STAGE" -exec touch -h -d "@$SOURCE_DATE_EPOCH" {} +

LIST="$WORK/initramfs.list"
{
    echo "dir /bin 0755 0 0"
    echo "dir /lib 0755 0 0"
    echo "dir /proc 0755 0 0"
    echo "dir /sys 0755 0 0"
    echo "dir /dev 0755 0 0"
    echo "dir /dev/pts 0755 0 0"
    echo "dir /mnt 0755 0 0"
    echo "dir /mnt/root 0755 0 0"
    echo "dir /mnt/data 0755 0 0"
    echo "dir /mnt/cache 0755 0 0"
    echo "dir /newroot 0755 0 0"
    echo "dir /hubvm-stubs 0755 0 0"
    echo "nod /dev/console 0600 0 0 c 5 1"
    echo "nod /dev/null 0666 0 0 c 1 3"
    echo "nod /dev/zero 0666 0 0 c 1 5"
    echo "nod /dev/sda 0660 0 0 b 8 0"
    for i in 0 1 2 3 4 5 6 7 8 9; do
        echo "nod /dev/mtd$i 0660 0 0 c 90 $((i * 2))"
        echo "nod /dev/mtdblock$i 0660 0 0 b 31 $i"
    done
    echo "file /bin/busybox $STAGE/bin/busybox 0755 0 0"
    echo "file /init $STAGE/pivot 0755 0 0"
    for stub in hal hcitool codex_hal_ltcp udhcpc.script; do
        echo "file /hubvm-stubs/$stub $STAGE/hubvm-stubs/$stub 0755 0 0"
    done
    for lib in "$STAGE"/lib/*; do
        echo "file /lib/$(basename "$lib") $lib 0755 0 0"
    done
    if [ -f "$ROOTFS/etc/busybox.links" ]; then
        awk -F/ '{print $NF}' "$ROOTFS/etc/busybox.links" | sort -u | while read -r name; do
            case "$name" in
                ''|busybox|linuxrc|sh) continue ;;
            esac
            echo "slink /bin/$name busybox 0777 0 0"
        done
    fi
    echo "slink /bin/sh busybox 0777 0 0"
} > "$LIST"
touch -d "@$SOURCE_DATE_EPOCH" "$LIST"

# --- configure: stock 4.15.600 config + Malta/VM fragment + initramfs ---
cd "$SRC"
cp "$STOCK_CONFIG" .config
echo "CONFIG_INITRAMFS_SOURCE=\"$LIST\"" >> .config
echo "CONFIG_INITRAMFS_ROOT_UID=0" >> .config
echo "CONFIG_INITRAMFS_ROOT_GID=0" >> .config
cat "$HERE/hubvm-2631.config" >> .config
set -- ARCH=mips CROSS_COMPILE="$CROSS" EXTRAVERSION= KCFLAGS="-std=gnu89 -Wno-error" KAFLAGS="-Wa,-mhard-float"
yes "" | make "$@" oldconfig >/dev/null 2>&1 || true

for opt in CONFIG_MIPS_MALTA CONFIG_CPU_BIG_ENDIAN CONFIG_PAGE_SIZE_4KB CONFIG_PCI \
           CONFIG_BLK_DEV_INITRD CONFIG_INITRAMFS_COMPRESSION_NONE CONFIG_UNION_FS \
           CONFIG_SQUASHFS CONFIG_SQUASHFS_SUPPORT_LZMA CONFIG_JFFS2_FS CONFIG_MTD \
           CONFIG_MTD_PARTITIONS CONFIG_MTD_BLOCK CONFIG_MTD_BLOCK2MTD \
           CONFIG_MTD_PHRAM CONFIG_MTD_CMDLINE_PARTS CONFIG_ATA CONFIG_ATA_PIIX \
           CONFIG_BLK_DEV_SD CONFIG_PCNET32 CONFIG_SERIAL_8250_CONSOLE \
           CONFIG_SERIAL_8250_PCI; do
    grep -qx "$opt=y" .config || { echo "Error: $opt is not =y in the final .config" >&2; exit 1; }
done

echo "building Linux 2.6.31 (Logitech tree) for Malta (-j$JOBS)"
# Ensure compile.h and initramfs regenerate deterministically on incremental builds.
rm -f include/linux/compile.h usr/initramfs_data.cpio* usr/initramfs_data*.o
make "$@" -j"$JOBS" vmlinux

cp vmlinux "$OUT/vmlinux-hubvm-2631"
cp .config "$OUT/vmlinux-hubvm-2631.config"
echo "built $OUT/vmlinux-hubvm-2631 ($(stat -c %s "$OUT/vmlinux-hubvm-2631") bytes)"
sha256sum "$OUT/vmlinux-hubvm-2631"
