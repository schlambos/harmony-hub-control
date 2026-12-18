#!/bin/sh
# hub-vm kernel build, inner half: runs on a Linux host with the pinned
# mips-linux-gnu GCC 13.3.0 (directly, or inside the Dockerfile image via
# build-kernel.sh). See build-kernel.sh for the pins and why.
set -eu

KVER=6.18.65
KSHA256=c92606f956f09dc50b5a0e2af9e86763fce27ada1647de97f8d1ac8cfc95801d
KURL="https://cdn.kernel.org/pub/linux/kernel/v6.x/linux-$KVER.tar.xz"
GCC_VERSION=13.3.0
CROSS=mips-linux-gnu-

HERE="${HUBVM_DIR:?HUBVM_DIR not set (run via build-kernel.sh)}"
ROOTFS="${STOCK_ROOTFS_DIR:?STOCK_ROOTFS_DIR not set (run via build-kernel.sh)}"
CACHE="${HUBVM_CACHE:-$HOME/.cache/hubvm}"
DL="$CACHE/dl"
# In Docker, WORK is a named volume on the VM's native filesystem: GNU tar
# cannot restore directory timestamps over a virtiofs bind mount ("Directory
# renamed before its status could be extracted"), which is what killed the
# first builds. build-kernel.sh sets HUBVM_WORK=/work there.
WORK="${HUBVM_WORK:-$CACHE/work}"
SRC="$WORK/linux-$KVER"
BUILD="$WORK/build"
OUT="$HERE/out"
JOBS="${JOBS:-$(nproc)}"

# Reproducible build identity.
export SOURCE_DATE_EPOCH="${SOURCE_DATE_EPOCH:-1796428800}"
export KBUILD_BUILD_TIMESTAMP="$(LC_ALL=C date -u -d "@$SOURCE_DATE_EPOCH")"
export KBUILD_BUILD_USER=hubvm KBUILD_BUILD_HOST=hubvm KBUILD_BUILD_VERSION=1
export LC_ALL=C

for t in "${CROSS}gcc" flex bison bc xz python3 cpio patch sha256sum curl; do
    command -v "$t" >/dev/null || { echo "Error: $t not found (use build-kernel.sh / Docker)" >&2; exit 1; }
done
gccv="$(${CROSS}gcc -dumpfullversion)"
[ "$gccv" = "$GCC_VERSION" ] || { echo "Error: ${CROSS}gcc is $gccv, pinned $GCC_VERSION" >&2; exit 1; }
[ -f "$ROOTFS/bin/busybox" ] || { echo "Error: $ROOTFS/bin/busybox missing" >&2; exit 1; }

mkdir -p "$DL" "$WORK" "$OUT"
KTAR="$DL/linux-$KVER.tar.xz"
if [ ! -f "$KTAR" ]; then
    curl -fsSL -o "$KTAR.part" "$KURL" && mv "$KTAR.part" "$KTAR"
fi
echo "$KSHA256  $KTAR" | sha256sum -c --quiet - || { echo "Error: $KTAR is not the pinned $KVER tarball" >&2; exit 1; }

# Unpack once per fragment change; the build directory is recreated per run.
STAMP=$(sha256sum "$HERE/hubvm.config" "$HERE"/patches/*.patch | sha256sum | cut -c1-16)
if [ "$(cat "$SRC/.hubvm-prepared" 2>/dev/null)" != "$STAMP" ]; then
    rm -rf "$SRC" "$BUILD"
    mkdir -p "$SRC"
    tar --delay-directory-restore -xJf "$KTAR" -C "$SRC" --strip-components=1
    for p in "$HERE"/patches/*.patch; do
        patch -d "$SRC" -p1 --forward --quiet < "$p" \
            || { echo "Error: patch $p does not apply to Linux $KVER" >&2; exit 1; }
    done
    echo "$STAMP" > "$SRC/.hubvm-prepared"
fi

# --- initramfs: stock BusyBox + uClibc loader/libs, our /init, VM stubs ---
STAGE="$WORK/initramfs-root"
rm -rf "$STAGE"
mkdir -p "$STAGE/bin" "$STAGE/lib" "$STAGE/hubvm-stubs" "$STAGE/proc" "$STAGE/sys" \
    "$STAGE/dev/pts" "$STAGE/mnt/root" "$STAGE/mnt/data" "$STAGE/mnt/cache" "$STAGE/newroot"
cp -L "$ROOTFS/bin/busybox" "$STAGE/bin/busybox"
chmod 755 "$STAGE/bin/busybox"
for lib in ld-uClibc.so.0 libc.so.0 libcrypt.so.0 libdl.so.0 libgcc_s.so.1 libm.so.0 \
           libnsl.so.0 libpthread.so.0 libresolv.so.0 librt.so.0 libutil.so.0; do
    if [ -e "$ROOTFS/lib/$lib" ]; then
        cp -L "$ROOTFS/lib/$lib" "$STAGE/lib/$lib"
    fi
done
# The early init is a small static helper (pivot.c): the stock BusyBox has
# no chroot/switch_root/pivot_root applets to pivot with from a script.
"${CROSS}gcc" -static -O2 -Wall -o "$STAGE/pivot" "$HERE/pivot.c"
chmod 755 "$STAGE/pivot"
for stub in hal hcitool codex_hal_ltcp udhcpc.script; do
    cp "$HERE/stubs/$stub" "$STAGE/hubvm-stubs/$stub"
    chmod 755 "$STAGE/hubvm-stubs/$stub"
done

LIST="$WORK/initramfs.list"
{
    echo "dir /bin 0755 0 0"
    echo "dir /lib 0755 0 0"
    echo "dir /proc 0755 0 0"
    echo "dir /sys 0755 0 0"
    echo "dir /dev 0755 0 0"
    echo "dir /dev/pts 0755 0 0"
    echo "dir /mnt/root 0755 0 0"
    echo "dir /mnt/data 0755 0 0"
    echo "dir /mnt/cache 0755 0 0"
    echo "dir /newroot 0755 0 0"
    echo "dir /hubvm-stubs 0755 0 0"
    echo "nod /dev/console 0600 0 0 c 5 1"
    echo "nod /dev/null 0666 0 0 c 1 3"
    echo "nod /dev/zero 0666 0 0 c 1 5"
    echo "file /bin/busybox $STAGE/bin/busybox 0755 0 0"
    echo "file /init $STAGE/pivot 0755 0 0"
    for stub in hal hcitool codex_hal_ltcp udhcpc.script; do
        echo "file /hubvm-stubs/$stub $STAGE/hubvm-stubs/$stub 0755 0 0"
    done
    for lib in "$STAGE"/lib/*; do
        # 0755, not 0644: the kernel opens a dynamic binary's PT_INTERP
        # loader with an exec-permission check, so a 0644 ld.so makes
        # every stock binary fail execve with EACCES ("Failed to execute
        # /init (error -13)") even though the binary itself is 0755.
        echo "file /lib/$(basename "$lib") $lib 0755 0 0"
    done
    # Applet links from the stock firmware's own list, so /init only ever
    # calls applets the hub's BusyBox actually has (no wc, no switch_root).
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

# --- configure: malta_defconfig + hubvm.config + generated initramfs ---
mkdir -p "$BUILD"
make -C "$SRC" O="$BUILD" ARCH=mips CROSS_COMPILE="$CROSS" malta_defconfig >/dev/null
"$SRC/scripts/kconfig/merge_config.sh" -m -O "$BUILD" "$BUILD/.config" "$HERE/hubvm.config" >/dev/null
echo "CONFIG_INITRAMFS_SOURCE=\"$LIST\"" >> "$BUILD/.config"
make -C "$SRC" O="$BUILD" ARCH=mips CROSS_COMPILE="$CROSS" olddefconfig >/dev/null

for opt in CONFIG_CPU_BIG_ENDIAN CONFIG_PAGE_SIZE_4KB CONFIG_BLK_DEV_INITRD \
           CONFIG_DEVTMPFS CONFIG_OVERLAY_FS CONFIG_SQUASHFS CONFIG_SQUASHFS_LZMA CONFIG_JFFS2_FS \
           CONFIG_JFFS2_FS_XATTR CONFIG_MTD CONFIG_MTD_BLOCK CONFIG_MTD_BLOCK2MTD \
           CONFIG_MTD_PHRAM CONFIG_MTD_CMDLINE_PARTS CONFIG_ATA_PIIX CONFIG_PCNET32 \
           CONFIG_SERIAL_8250_CONSOLE; do
    grep -qx "$opt=y" "$BUILD/.config" || { echo "Error: $opt is not =y in the final .config" >&2; exit 1; }
done

echo "building Linux $KVER for Malta (-j$JOBS)"
make -C "$SRC" O="$BUILD" ARCH=mips CROSS_COMPILE="$CROSS" -j"$JOBS" vmlinux

cp "$BUILD/vmlinux" "$OUT/vmlinux-hubvm"
cp "$BUILD/.config" "$OUT/vmlinux-hubvm.config"
echo "built $OUT/vmlinux-hubvm ($(stat -c %s "$OUT/vmlinux-hubvm") bytes)"
sha256sum "$OUT/vmlinux-hubvm"
