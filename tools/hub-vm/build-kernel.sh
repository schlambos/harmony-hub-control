#!/bin/sh
# hub-vm: build the generic big-endian Malta kernel for qemu-system-mips.
#
#   sh tools/hub-vm/build-kernel.sh [--kernel 2631|618]
#
# Default: --kernel 2631 (Path A: Logitech's 2.6.31 tree + stock 4.15.600
# config adapted to Malta, Bootlin GCC 5.4.0 in Docker).
# Use --kernel 618 for Path B (Linux 6.18.65 + GCC 13.3.0).
#
# Both kernels embed an initramfs whose /init and BusyBox are the hub's own
# stock ones (copied from the extracted 4.15.600 rootfs), so no host tool runs
# in the guest. The stock firmware is Logitech's and is never in the repo: the
# rootfs is looked up locally ($STOCK_ROOTFS_DIR, re/rootfs-pristine or
# ../re/rootfs-pristine) and the build refuses without it.
#
# Output: out/vmlinux-hubvm-2631 (+ .config) for 2631, out/vmlinux-hubvm for 618.
# out/ is gitignored: the kernel embeds stock firmware binaries.
set -eu

HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
REPO_ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)
export HUBVM_CACHE="${HUBVM_CACHE:-$HOME/.cache/hubvm}"
KERNEL="${HUBVM_KERNEL:-2631}"

while [ "$#" -gt 0 ]; do
    case $1 in
        --kernel) KERNEL=$2; shift 2 ;;
        *) echo "usage: $0 [--kernel 2631|618]" >&2; exit 2 ;;
    esac
done

case "$KERNEL" in
    2631|618) ;;
    *) echo "FAIL: --kernel must be 2631 or 618" >&2; exit 2 ;;
esac

ROOTFS=""
for candidate in "${STOCK_ROOTFS_DIR:-}" "$REPO_ROOT/re/rootfs-pristine" "$REPO_ROOT/../re/rootfs-pristine"; do
    [ -n "$candidate" ] || continue
    if [ -f "$candidate/bin/busybox" ]; then
        ROOTFS=$(CDPATH= cd -- "$candidate" && pwd)
        break
    fi
done
if [ -z "$ROOTFS" ]; then
    echo "FAIL: the stock firmware root filesystem is not present (re/rootfs-pristine" >&2
    echo "      or \$STOCK_ROOTFS_DIR); cannot build the initramfs" >&2
    exit 1
fi
export STOCK_ROOTFS_DIR="$ROOTFS"
export HUBVM_DIR="$HERE"

mkdir -p "$HUBVM_CACHE/dl" "$HERE/out"

if [ "$KERNEL" = "618" ]; then
    GCC_VERSION=13.3.0
    have_gcc() {
        command -v mips-linux-gnu-gcc >/dev/null 2>&1 || command -v mips-linux-gnu-gcc-13 >/dev/null 2>&1 || return 1
        v=$(mips-linux-gnu-gcc -dumpfullversion 2>/dev/null || mips-linux-gnu-gcc-13 -dumpfullversion)
        [ "$v" = "$GCC_VERSION" ]
    }

    if have_gcc; then
        exec sh "$HERE/build-kernel-inner.sh"
    fi

    command -v docker >/dev/null 2>&1 || {
        echo "FAIL: mips-linux-gnu-gcc $GCC_VERSION not found and Docker is not available" >&2
        echo "      install gcc-mips-linux-gnu=13.3.0 (Ubuntu 24.04) or start Docker" >&2
        exit 1
    }
    IMAGE=hubvm-kernel:2
    if ! docker image inspect "$IMAGE" >/dev/null 2>&1; then
        echo "building $IMAGE (once)"
        docker build -q -t "$IMAGE" -f "$HERE/Dockerfile" "$HERE" >/dev/null
    fi
    docker volume create hubvm-work >/dev/null
    exec docker run --rm \
        -v "$HERE:$HERE" -v "$HUBVM_CACHE/dl:$HUBVM_CACHE/dl" -v "$ROOTFS:$ROOTFS:ro" \
        -v hubvm-work:/work \
        -e HUBVM_CACHE -e HUBVM_WORK=/work -e HUBVM_DIR="$HERE" -e STOCK_ROOTFS_DIR="$ROOTFS" \
        -w "$HERE" "$IMAGE" sh "$HERE/build-kernel-inner.sh"
fi

# --- 2.6.31 (Path A) ---------------------------------------------------------
TOOLCHAIN_TAR=mips32--uclibc--stable-2017.05-toolchains-1-1.tar.bz2
TOOLCHAIN_SHA256=a75aeb0f82eaeaf1989a7dfdf80219486b5ed1470c29c6f253fbcf824922c29f
KERNEL_ZIP=Harmony.hub.4.3.48.mips-linux-2.6.31.tar.zip
KERNEL_SHA256=e2a0bed81faaa459934bae21da0794e570a40aefc391fb0b76703935ad328113

seed_dl() { # dest sha256 candidates...
    _dest="$HUBVM_CACHE/dl/$1" _sha=$2
    shift 2
    [ -f "$_dest" ] && return 0
    for _cand in "$@"; do
        [ -n "$_cand" ] && [ -f "$_cand" ] || continue
        _got=$(shasum -a 256 "$_cand" 2>/dev/null | awk '{print $1}' || sha256sum "$_cand" | awk '{print $1}')
        if [ "$_got" = "$_sha" ]; then
            cp "$_cand" "$_dest.part" && mv "$_dest.part" "$_dest"
            return 0
        fi
    done
}

seed_dl "$TOOLCHAIN_TAR" "$TOOLCHAIN_SHA256" \
    "${HUBVM_TOOLCHAIN_TAR:-}" \
    "$REPO_ROOT/build/toolchains/$TOOLCHAIN_TAR" \
    "$REPO_ROOT/build/toolchains/ci-cache/toolchains/$TOOLCHAIN_TAR" \
    "$REPO_ROOT/../harmony-hub-control/build/toolchains/ci-cache/toolchains/$TOOLCHAIN_TAR" \
    "$REPO_ROOT/../wt-matter-usb-plumbing/build/toolchains/ci-cache/toolchains/$TOOLCHAIN_TAR"

seed_dl "$KERNEL_ZIP" "$KERNEL_SHA256" \
    "${HUBVM_KERNEL_ZIP:-}" \
    "$REPO_ROOT/../release-2.6.0-rc4-CANCELLED-d2b50085/final/$KERNEL_ZIP" \
    "$REPO_ROOT/../release-2.6.0-rc3/extra/$KERNEL_ZIP" \
    "$REPO_ROOT/../release-2.6.0-rc2/extra/$KERNEL_ZIP" \
    "$REPO_ROOT/../release-2.5.0-53f7bbd-extra/$KERNEL_ZIP"

have_gcc_2631() {
    command -v mips-buildroot-linux-uclibc-gcc >/dev/null 2>&1 || return 1
    [ "$(mips-buildroot-linux-uclibc-gcc -dumpversion 2>/dev/null)" = "5.4.0" ]
}

if have_gcc_2631; then
    exec sh "$HERE/build-kernel-2631-inner.sh"
fi

command -v docker >/dev/null 2>&1 || {
    echo "FAIL: mips-buildroot-linux-uclibc-gcc 5.4.0 not found and Docker is not available" >&2
    exit 1
}
IMAGE=hubvm-kernel-2631:1
if ! docker image inspect "$IMAGE" >/dev/null 2>&1; then
    echo "building $IMAGE (once)"
    docker build -q --platform linux/amd64 -t "$IMAGE" -f "$HERE/Dockerfile.2631" "$HERE" >/dev/null
fi
docker volume create hubvm-2631-work >/dev/null
exec docker run --rm --platform linux/amd64 \
    -v "$REPO_ROOT:$REPO_ROOT" -v "$HUBVM_CACHE/dl:$HUBVM_CACHE/dl" -v "$ROOTFS:$ROOTFS:ro" \
    -v hubvm-2631-work:/work \
    -e HUBVM_CACHE -e HUBVM_WORK=/work -e HUBVM_DIR="$HERE" -e STOCK_ROOTFS_DIR="$ROOTFS" \
    -w "$HERE" "$IMAGE" sh "$HERE/build-kernel-2631-inner.sh"
