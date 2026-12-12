#!/bin/sh
# hub-vm: build the generic big-endian Malta kernel for qemu-system-mips.
#
#   sh tools/hub-vm/build-kernel.sh
#
# Pinned: Linux 6.18.65 (kernel.org tarball, sha256 below), Ubuntu 24.04
# mips-linux-gnu GCC 13.3.0 cross toolchain, arch/mips/configs/malta_defconfig
# plus hubvm.config. The kernel embeds an initramfs whose /init and BusyBox
# are the hub's own stock ones (copied from the extracted 4.15.600 rootfs),
# so no host tool runs in the guest. The stock firmware is Logitech's and is
# never in the repo: the rootfs is looked up locally ($STOCK_ROOTFS_DIR,
# re/rootfs-pristine, ../re/rootfs-pristine) and the build refuses without it.
#
# With a matching mips-linux-gnu-gcc on PATH this runs directly (a Linux
# host or an ubuntu CI runner works); otherwise it builds and runs inside
# the pinned Docker image (Dockerfile). Output: out/vmlinux-hubvm (+ .config).
# out/ is gitignored: the kernel embeds stock firmware binaries.
set -eu

HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
REPO_ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)
export HUBVM_CACHE="${HUBVM_CACHE:-$HOME/.cache/hubvm}"
GCC_VERSION=13.3.0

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

have_gcc() {
    command -v mips-linux-gnu-gcc >/dev/null 2>&1 || command -v mips-linux-gnu-gcc-13 >/dev/null 2>&1 || return 1
    v=$(mips-linux-gnu-gcc -dumpfullversion 2>/dev/null || mips-linux-gnu-gcc-13 -dumpfullversion)
    [ "$v" = "$GCC_VERSION" ]
}

if have_gcc; then
    exec sh "$HERE/build-kernel-inner.sh"
fi

# No matching cross compiler here: use the pinned Docker image. This
# directory and the tarball cache are mounted at their host paths; the
# kernel work tree lives in a named Docker volume (native VM filesystem:
# GNU tar cannot extract over a virtiofs bind mount, see the inner script).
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
