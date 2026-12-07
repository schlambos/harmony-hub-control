#!/bin/sh
# Run with k6-stage, in a private mount namespace. The input is an unpacked
# build.sh module set, named after its SHA256SUMS. Only mtd5 is changed on flash.
set -eu
umask 077
export LC_ALL=C
bb=${BUSYBOX:-/data/codex/bin/busybox-extra}
device=/dev/mtdblock5

fail() {
    echo "Module staging stopped: $*" >&2
    exit 1
}

checksum() {
    result=$("$bb" sha256sum "$1") || return 1
    echo "${result%% *}"
}

check_files() (
    cd "$1"
    "$bb" sha256sum -c SHA256SUMS
)

[ "$#" -eq 1 ] || fail "expected the directory of an unpacked set"
source=$("$bb" realpath "$1")
id=${source##*/}
[ -f "$source/SHA256SUMS" ] && [ ! -L "$source/SHA256SUMS" ] ||
    fail "no SHA256SUMS in $source"
[ "$id" = "$(checksum "$source/SHA256SUMS")" ] ||
    fail "directory name does not match the manifest hash"
while read -r hash name extra; do
    case "$name" in
        *[!a-zA-Z0-9_.-]*) fail "invalid filename $name" ;;
        *.ko|load.list|wpa_supplicant) ;;
        *) fail "invalid filename $name" ;;
    esac
    [ -z "$extra" ] && [ -f "$source/$name" ] && [ ! -L "$source/$name" ] ||
        fail "invalid manifest entry for $name"
done < "$source/SHA256SUMS"
check_files "$source" >/dev/null

self_ns=$("$bb" readlink /proc/self/ns/mnt)
init_ns=$("$bb" readlink /proc/1/ns/mnt)
[ "$self_ns" != "$init_ns" ] || fail "run this script with k6-stage"
[ "$(cat /sys/class/mtd/mtd5/name)" = cache ] &&
    [ "$(cat /sys/class/mtd/mtd5/size)" = 5242880 ] || fail "mtd5 is not the stock cache partition"
flags=$(cat /sys/class/mtd/mtd5/flags)
[ "$((flags & 0x400))" -ne 0 ] || fail "the running kernel marks mtd5 read-only"

# Lock the tmpfs directory inode (visible in every staging namespace) without
# leaving a stale lock file or accepting a symlink from /tmp.
exec 9</tmp
"$bb" flock -n 9 || fail "another staging operation is running"
if "$bb" grep -q "^$device " /proc/mounts; then
    fail "the cache is already mounted outside the staging tool"
fi
store=$("$bb" mktemp -d /tmp/k6-store.XXXXXX)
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
mount -t jffs2 -o rw,nodev,nosuid,noexec "$device" "$store"
mounted=1
"$bb" grep -q "^$device $store jffs2 rw," /proc/mounts || fail "cache mount is not writable"

sets="$store/kernel6/sets"
[ ! -L "$store/kernel6" ] && [ ! -L "$sets" ] || fail "unexpected symlink in the cache store"
mkdir -p "$sets"
dest="$sets/$id"
[ ! -L "$dest" ] || fail "unexpected symlink at $id"
if [ -f "$dest/SHA256SUMS" ] && [ "$id" = "$(checksum "$dest/SHA256SUMS")" ] &&
    check_files "$dest" >/dev/null; then
    echo "Module set $id already verified"
    "$bb" df -k "$store"
    exit 0
fi

# A cut may leave an unpublished set with this ID. Rebuild only that set
# from the checked input; other versions, even a damaged older one, stay put.
if [ -d "$dest" ]; then
    rm -rf "$dest"
fi
mkdir "$dest"
while read -r hash name; do
    for file in "$sets"/*/"$name"; do
        [ -f "$file" ] && [ ! -L "$file" ] || continue
        [ "$(checksum "$file")" = "$hash" ] || continue
        ln "$file" "$dest/$name"
        break
    done
    [ -f "$dest/$name" ] || cp "$source/$name" "$dest/$name"
done < "$source/SHA256SUMS"
# The manifest is the commit record. It is written only after the files
# have been checked against the input and synced, and checked again on boot.
(cd "$dest" && "$bb" sha256sum -c "$source/SHA256SUMS")
"$bb" sync
cp "$source/SHA256SUMS" "$dest/SHA256SUMS"
"$bb" sync
[ "$(checksum "$dest/SHA256SUMS")" = "$id" ] || fail "manifest readback differs"
"$bb" df -k "$store"
echo "Module set $id staged and verified"
