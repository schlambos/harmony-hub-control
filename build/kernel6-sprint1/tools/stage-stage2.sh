#!/bin/sh
# Stage a stage-2 Linux 6.18 kernel.uImage on mtd5 (/kernel6/boot/<id>/) for the
# one-slot mtd1 kexec trampoline. Run under k6-stage (private mount namespace).
#
# Input: an unpacked stage-2 bundle directory named after sha256sum(SHA256SUMS),
# containing SHA256SUMS and kernel.uImage. Updates /kernel6/boot/previous (when
# another verified active kernel exists) and /kernel6/boot/active atomically.
set -eu
umask 077
export LC_ALL=C
bb=${BUSYBOX:-/data/codex/bin/busybox-extra}
device=/dev/mtdblock5

fail() {
    echo "Stage-2 staging stopped: $*" >&2
    exit 1
}

checksum() {
    result=$("$bb" sha256sum "$1") || return 1
    echo "${result%% *}"
}

[ "$#" -eq 1 ] || fail "expected the directory of an unpacked stage-2 kernel bundle"
source=$("$bb" realpath "$1")
id=${source##*/}
[ -f "$source/SHA256SUMS" ] && [ ! -L "$source/SHA256SUMS" ] ||
    fail "no SHA256SUMS in $source"
[ "$id" = "$(checksum "$source/SHA256SUMS")" ] ||
    fail "directory name does not match the manifest hash"
read -r hash name extra < "$source/SHA256SUMS" || fail "empty SHA256SUMS"
[ -z "$extra" ] && [ "$name" = "kernel.uImage" ] ||
    fail "manifest must list only kernel.uImage"
[ -f "$source/kernel.uImage" ] && [ ! -L "$source/kernel.uImage" ] ||
    fail "missing kernel.uImage"
[ "$(checksum "$source/kernel.uImage")" = "$hash" ] ||
    fail "kernel.uImage does not match SHA256SUMS"

# Same 64 MB Hub guard as stage-module-set.sh (32 MB support is unmeasured).
mem_kb=0
while read -r _k _v _rest; do [ "$_k" = "MemTotal:" ] && mem_kb=$_v; done < /proc/meminfo
case "$mem_kb" in ''|*[!0-9]*) mem_kb=0 ;; esac
[ "$mem_kb" -ge 40000 ] ||
    fail "refusing to stage Linux 6.18 on a 32 MB hub (MemTotal ${mem_kb} kB)"

if [ -r /proc/self/ns/mnt ]; then
    self_ns=$("$bb" readlink /proc/self/ns/mnt)
    init_ns=$("$bb" readlink /proc/1/ns/mnt)
    [ "$self_ns" != "$init_ns" ] || fail "run this script with k6-stage"
else
    [ "${K6_STAGE_NS:-}" = 1 ] || fail "run this script with k6-stage"
fi
[ "$(cat /sys/class/mtd/mtd5/name)" = cache ] &&
    [ "$(cat /sys/class/mtd/mtd5/size)" = 5242880 ] || fail "mtd5 is not the stock cache partition"
flags=$(cat /sys/class/mtd/mtd5/flags)
[ "$((flags & 0x400))" -ne 0 ] || fail "the running kernel marks mtd5 read-only"

exec 9</tmp
"$bb" flock -n 9 || fail "another staging operation is running"
store=$("$bb" mktemp -d /tmp/k6-boot.XXXXXX) || fail "cannot create a mount point"
mounted=0
cleanup() {
    status=$?
    trap - EXIT
    if [ "$mounted" -eq 1 ] && ! umount "$store"; then
        status=1
    fi
    "$bb" rmdir "$store" || status=1
    exit "$status"
}
trap cleanup EXIT
trap 'exit 1' HUP INT TERM
store=$("$bb" realpath "$store") || fail "cannot resolve the mount point"
mount -t jffs2 -o rw,nodev,nosuid,noexec "$device" "$store" || fail "cannot mount $device"
mounted=1
"$bb" grep -q "^$device $store jffs2 rw," /proc/mounts || fail "cache mount is not writable"

boot="$store/kernel6/boot"
[ ! -L "$store/kernel6" ] && [ ! -L "$boot" ] || fail "unexpected symlink in the cache store"
mkdir -p "$boot" || fail "cannot create $boot"
dest="$boot/$id"
[ ! -L "$dest" ] || fail "unexpected symlink at $id"

if [ ! -f "$dest/SHA256SUMS" ] || [ "$id" != "$(checksum "$dest/SHA256SUMS")" ] ||
    [ ! -f "$dest/kernel.uImage" ] || [ "$(checksum "$dest/kernel.uImage")" != "$hash" ]; then
    [ ! -d "$dest" ] || rm -rf "$dest" || fail "cannot remove incomplete stage-2 $id"
    mkdir "$dest" || fail "cannot create $dest"
    cp "$source/kernel.uImage" "$dest/kernel.uImage" || fail "cannot copy kernel.uImage (check mtd5 free space)"
    [ "$(checksum "$dest/kernel.uImage")" = "$hash" ] || fail "staged kernel.uImage differs"
    "$bb" sync || fail "sync failed"
    cp "$source/SHA256SUMS" "$dest/SHA256SUMS" || fail "cannot write SHA256SUMS"
    "$bb" sync || fail "sync failed"
    [ "$(checksum "$dest/SHA256SUMS")" = "$id" ] || fail "manifest readback differs"
fi

if [ -f "$boot/active" ]; then
    old_id=$(cat "$boot/active")
    if [ -n "$old_id" ] && [ "$old_id" != "$id" ] && [ -f "$boot/$old_id/SHA256SUMS" ]; then
        printf '%s\n' "$old_id" > "$boot/previous.new" || fail "cannot write previous.new"
        "$bb" sync || fail "sync failed"
        mv "$boot/previous.new" "$boot/previous" || fail "cannot update previous pointer"
    fi
fi

printf '%s\n' "$id" > "$boot/active.new" || fail "cannot write active.new"
"$bb" sync || fail "sync failed"
mv "$boot/active.new" "$boot/active" || fail "cannot update active pointer"
"$bb" sync || fail "sync failed"
[ "$(cat "$boot/active")" = "$id" ] || fail "active pointer readback differs"
"$bb" df -k "$store"
echo "Stage-2 kernel $id staged and activated"
