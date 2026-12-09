#!/bin/sh
# Stage the Sprint 2 dongle set (USB Ethernet, storage, MT76 Wi-Fi, btusb + approved
# firmware) on mtd5, beside the core module sets, with k6-stage. The hub boots and
# networks without this set; userland services load it after stock init is up.
# Input: an unpacked dongle set directory named after its SHA256SUMS hash.
set -eu
umask 077
export LC_ALL=C
bb=${BUSYBOX:-/data/codex/bin/busybox-extra}
device=/dev/mtdblock5

fail() {
    echo "Dongle staging stopped: $*" >&2
    exit 1
}

checksum() {
    result=$("$bb" sha256sum "$1") || return 1
    echo "${result%% *}"
}

[ "$#" -eq 1 ] || fail "expected the directory of an unpacked dongle set"
source=$("$bb" realpath "$1")
id=${source##*/}
[ -f "$source/SHA256SUMS" ] && [ ! -L "$source/SHA256SUMS" ] ||
    fail "no SHA256SUMS in $source"
[ "$id" = "$(checksum "$source/SHA256SUMS")" ] ||
    fail "directory name does not match the manifest hash"
# verify every listed file (flat .ko files, load.list, firmware/... paths)
verified=0
while read -r hash name extra; do
    name=${name#./}
    [ -z "$extra" ] && [ -f "$source/$name" ] && [ ! -L "$source/$name" ] || fail "invalid entry $name"
    [ "$(checksum "$source/$name")" = "$hash" ] || fail "hash mismatch for $name"
    verified=$((verified + 1))
done < "$source/SHA256SUMS"
[ "$verified" -gt 0 ] || fail "empty set"

if [ -r /proc/self/ns/mnt ]; then
    [ "$("$bb" readlink /proc/self/ns/mnt)" != "$("$bb" readlink /proc/1/ns/mnt)" ] ||
        fail "run this script with k6-stage"
else
    [ "${K6_STAGE_NS:-}" = 1 ] || fail "run this script with k6-stage"
fi
[ "$(cat /sys/class/mtd/mtd5/name)" = cache ] &&
    [ "$(cat /sys/class/mtd/mtd5/size)" = 5242880 ] || fail "mtd5 is not the stock cache partition"

exec 9</tmp
"$bb" flock -n 9 || fail "another staging operation is running"
store=$("$bb" mktemp -d /tmp/k6-store.XXXXXX) || fail "cannot create a mount point"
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

sets="$store/kernel6/dongle"
[ ! -L "$store/kernel6" ] && [ ! -L "$sets" ] || fail "unexpected symlink in the cache store"
mkdir -p "$sets" || fail "cannot create $sets"
dest="$sets/$id"
[ ! -L "$dest" ] || fail "unexpected symlink at $id"
if [ -f "$dest/SHA256SUMS" ] && [ "$id" = "$(checksum "$dest/SHA256SUMS")" ]; then
    echo "Dongle set $id already verified"
    "$bb" df -k "$store"
    exit 0
fi
[ ! -d "$dest" ] || rm -rf "$dest" || fail "cannot remove the incomplete set $id"
mkdir -p "$dest/fw" || fail "cannot create $dest"
# copy in manifest order; firmware paths keep their /lib/firmware layout
while read -r hash name extra; do
    name=${name#./}
    case "$name" in
        */*) mkdir -p "$dest/${name%/*}" ;;
    esac
    cp "$source/$name" "$dest/$name" || fail "cannot copy $name"
done < "$source/SHA256SUMS"
while read -r hash name extra; do
    name=${name#./}
    [ "$(checksum "$dest/$name")" = "$hash" ] || fail "staged file differs: $name"
done < "$source/SHA256SUMS"
echo "$verified files verified on the cache"
"$bb" sync || fail "sync failed"
cp "$source/SHA256SUMS" "$dest/SHA256SUMS" || fail "cannot write the manifest"
"$bb" sync || fail "sync failed"
[ "$(checksum "$dest/SHA256SUMS")" = "$id" ] || fail "manifest readback differs"
"$bb" df -k "$store"
echo "Dongle set $id staged and verified"
