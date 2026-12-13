#!/bin/sh
# Stage the Sprint 2 dongle set (USB Ethernet, storage, MT76/RTW88 Wi-Fi, btusb + approved
# firmware) for the 6.18 hub. The hub boots and networks without this set; userland services
# load it after stock init is up.
#
#   stage-dongle-set.sh [--target cache|data|usb] [--expect ID] DIR
#
#   DIR     an unpacked dongle set directory, named after its SHA256SUMS hash
#   --target cache  mtd5  -> /kernel6/dongle/<id>          (two-slot hubs, and one-slot
#                                                            hubs whose mtd5 still has room)
#   --target data   mtd4  -> /data/kernel6/dongle/<id>     (one-slot hubs; gated by the
#                                                            1,536 KiB mtd4 floor)
#   --target usb    a mounted USB filesystem -> /mnt/usb-storage/kernel6/dongle/<id>
#   --expect ID     the trusted dongle set ID of the matching build. Default: read
#                   /ram/codex-dongle-id, which /init writes from the value compiled into
#                   this image (the same way it pins MODULE_SET_ID). Never taken from the
#                   set being staged, and never from removable media.
#
# Every target verifies the whole set before it writes a byte and after it writes one:
# the directory name, the manifest hash, every file named in the manifest (modules, the
# load.list and dongle.dep the loader consumes, and the firmware), and rejects absolute
# paths, "..", symlinks and anything that is not a regular file. A missing, incompatible,
# corrupt or interrupted staging leaves the previous set in place and never touches core
# boot or networking.
set -eu
umask 077
export LC_ALL=C
bb=${BUSYBOX:-/bin/busybox}
device=
target=cache
expect=

# mtd4 ("data") must keep this much free: 512 KiB for a larger configuration and 1 MiB for
# updates and filesystem churn (README "Space and stock behavior").
DATA_FLOOR_KIB=1536
# mtd5 holds stage-2 + the core module set; a dongle set here must leave room to stage a
# replacement core set beside the running one. 448 KiB, matching stage-pack.sh (D18,
# 2026-12-12: lowered from 512 KiB so every dongle family fits after Matter step 1).
CACHE_FLOOR_KIB=448
# Headroom for JFFS2 node overhead and directory entries, on top of the file bytes.
OVERHEAD_KIB=128

fail() {
    echo "Dongle staging stopped: $*" >&2
    exit 1
}

checksum() {
    result=$("$bb" sha256sum "$1") || return 1
    echo "${result%% *}"
}

find_mtd_by_label() {
    [ -r /proc/mtd ] || return 1
    while IFS= read -r _line; do
        case "$_line" in mtd[0-9]*:*) ;; *) continue ;; esac
        _dev=${_line%%:*}
        _idx=${_dev#mtd}
        _lbl=${_line#*\"}
        _lbl=${_lbl%\"*}
        for _want in "$@"; do
            if [ "$_lbl" = "$_want" ]; then
                echo "$_idx"
                return 0
            fi
        done
    done < /proc/mtd
    return 1
}

check_mtd_writable() {
    _idx=$1 _role=$2
    if [ -r "/sys/class/mtd/mtd${_idx}/size" ]; then
        _sz=$(cat "/sys/class/mtd/mtd${_idx}/size")
        case "$_sz" in ''|*[!0-9]*) fail "mtd${_idx} ($_role) has invalid size" ;; esac
        [ "$_sz" -ge 1048576 ] && [ "$((_sz % 65536))" -eq 0 ] ||
            fail "mtd${_idx} ($_role) size ${_sz} is not a valid 64 KiB-aligned partition"
    fi
    if [ -r "/sys/class/mtd/mtd${_idx}/flags" ]; then
        _flags=$(cat "/sys/class/mtd/mtd${_idx}/flags")
        [ "$((_flags & 0x400))" -ne 0 ] || fail "the running kernel marks mtd${_idx} ($_role) read-only"
    fi
}

# A manifest entry is "<64 hex> <path>" and nothing else. The path must be relative, must
# not climb out of the set with "..", and must name a regular file that is not a symlink.
safe_name() {
    case "$1" in
        /*) return 1 ;;
        *..*) return 1 ;;
        '') return 1 ;;
    esac
    return 0
}

# verify_manifest DIR: every file DIR/SHA256SUMS names exists, is a regular non-symlink file
# inside DIR, and hashes to the listed value. Also requires the files the loader consumes.
verify_manifest() {
    _dir=$1
    _count=0
    _have_list=0
    _have_dep=0
    while read -r hash name extra; do
        [ -z "$extra" ] || return 1
        safe_name "$name" || return 1
        [ -f "$_dir/$name" ] && [ ! -L "$_dir/$name" ] || return 1
        [ "$(checksum "$_dir/$name")" = "$hash" ] || return 1
        case "$name" in
            load.list) _have_list=1 ;;
            dongle.dep) _have_dep=1 ;;
        esac
        _count=$((_count + 1))
    done < "$_dir/SHA256SUMS"
    [ "$_count" -gt 0 ] || return 1
    [ "$_have_list" = 1 ] || return 1
    [ "$_have_dep" = 1 ] || return 1
    return 0
}

# need_kib DIR: the bytes this set will occupy, as JFFS2/zlib would store them. gzip -9 per
# file is the closest portable stand-in for JFFS2's per-inode zlib compression.
need_kib() {
    _total=0
    while read -r _hash _name _extra; do
        _sz=$("$bb" gzip -9 -c "$1/$_name" 2>/dev/null | wc -c) || return 1
        _total=$((_total + _sz))
    done < "$1/SHA256SUMS"
    echo $(( (_total + 1023) / 1024 + OVERHEAD_KIB ))
}

free_kib() {
    "$bb" df -k "$1" | awk 'NR == 2 { print $4 }'
}

while [ "$#" -gt 0 ]; do
    case "$1" in
        --target) [ "$#" -ge 2 ] || fail "--target needs cache, data or usb"; target=$2; shift 2 ;;
        --expect) [ "$#" -ge 2 ] || fail "--expect needs a set ID"; expect=$2; shift 2 ;;
        -h|--help) sed -n '2,30p' "$0"; exit 0 ;;
        --) shift; break ;;
        -*) fail "unknown option $1" ;;
        *) break ;;
    esac
done
[ "$#" -eq 1 ] || fail "expected the directory of an unpacked dongle set"
case "$target" in
    cache|data|usb) ;;
    *) fail "--target must be cache, data or usb" ;;
esac

# The trusted ID: an explicit --expect, else what /init wrote from this image's own build.
if [ -z "$expect" ]; then
    [ -r /ram/codex-dongle-id ] || fail "no --expect and no /ram/codex-dongle-id; pass the dongle set ID of the matching build"
    expect=$(cat /ram/codex-dongle-id)
fi
case "$expect" in
    *[!0-9a-f]*|"") fail "--expect is not a SHA-256" ;;
esac
[ "${#expect}" -eq 64 ] || fail "--expect is not a SHA-256"

source=$("$bb" realpath "$1")
id=${source##*/}
[ -f "$source/SHA256SUMS" ] && [ ! -L "$source/SHA256SUMS" ] ||
    fail "no SHA256SUMS in $source"
# The directory name must be the expected ID and the manifest must hash to it: a set staged
# from a different build, or one that only agrees with itself, is refused.
[ "$id" = "$expect" ] ||
    fail "directory $id is not this build's dongle set $expect"
[ "$expect" = "$(checksum "$source/SHA256SUMS")" ] ||
    fail "the manifest does not hash to $expect"
verify_manifest "$source" || fail "the set does not verify (hash, path, symlink or missing load.list/dongle.dep)"

need=$(need_kib "$source") || fail "cannot size the set"
echo "Dongle set $id verified: needs about ${need} KiB on the target"

# --- target: usb -------------------------------------------------------------
# No flash is touched and no private namespace is needed: this writes to a filesystem the
# user already mounted. It is still verified before and after.
if [ "$target" = usb ]; then
    root=${USBPORT_STORAGE:-/mnt/usb-storage}
    "$bb" grep -q " $root " /proc/mounts || fail "$root is not mounted; mount the USB stick first"
    case "$("$bb" grep " $root " /proc/mounts)" in
        *noexec*|*ro,*) : ;;
    esac
    sets="$root/kernel6/dongle"
    [ ! -L "$root/kernel6" ] && [ ! -L "$sets" ] || fail "unexpected symlink under $root"
    mkdir -p "$sets" || fail "cannot create $sets"
    dest="$sets/$id"
    [ ! -L "$dest" ] || fail "unexpected symlink at $dest"
    if [ -f "$dest/SHA256SUMS" ] && [ ! -L "$dest/SHA256SUMS" ] &&
       [ "$id" = "$(checksum "$dest/SHA256SUMS")" ] && verify_manifest "$dest"; then
        echo "Dongle set $id already verified on USB storage"
        exit 0
    fi
    [ ! -d "$dest" ] || rm -rf "$dest" || fail "cannot remove the incomplete set $id"
    mkdir -p "$dest/fw" || fail "cannot create $dest"
    while read -r hash name extra; do
        case "$name" in
            */*) mkdir -p "$dest/${name%/*}" ;;
        esac
        cp "$source/$name" "$dest/$name" || fail "cannot copy $name"
    done < "$source/SHA256SUMS"
    verify_manifest "$dest" || fail "the staged set does not verify"
    cp "$source/SHA256SUMS" "$dest/SHA256SUMS" || fail "cannot write the manifest"
    [ "$id" = "$(checksum "$dest/SHA256SUMS")" ] || fail "manifest readback differs"
    "$bb" sync || fail "sync failed"
    echo "Dongle set $id staged and verified on $root"
    exit 0
fi

# --- targets that write flash: k6-stage's private namespace -------------------
if [ -r /proc/self/ns/mnt ]; then
    [ "$("$bb" readlink /proc/self/ns/mnt)" != "$("$bb" readlink /proc/1/ns/mnt)" ] ||
        fail "run this script with k6-stage"
else
    [ "${K6_STAGE_NS:-}" = 1 ] || fail "run this script with k6-stage"
fi

if [ "$target" = data ]; then
    mtd_idx=$(find_mtd_by_label data) || fail "data MTD partition not found in /proc/mtd"
    check_mtd_writable "$mtd_idx" data
    device="/dev/mtdblock${mtd_idx}"
    rel=data/kernel6/dongle
else
    mtd_idx=$(find_mtd_by_label store cache) || fail "store/cache MTD partition not found in /proc/mtd"
    check_mtd_writable "$mtd_idx" store
    device="/dev/mtdblock${mtd_idx}"
    rel=kernel6/dongle
fi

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
"$bb" grep -q "^$device $store jffs2 rw," /proc/mounts || fail "the mount is not writable"

# Strict free-space gate, before anything is written.
avail=$(free_kib "$store") || fail "cannot read the free space"
if [ "$target" = data ]; then
    floor=$DATA_FLOOR_KIB
    [ "$avail" -gt "$((need + floor))" ] ||
        fail "mtd4 has ${avail} KiB free; this set needs about ${need} KiB and mtd4 must keep ${floor} KiB free"
else
    floor=$CACHE_FLOOR_KIB
    [ "$avail" -gt "$((need + floor))" ] ||
        fail "mtd5 has ${avail} KiB free; this set needs about ${need} KiB and mtd5 must keep ${floor} KiB free"
fi

sets="$store/$rel"
[ ! -L "${sets%/*}" ] && [ ! -L "$sets" ] || fail "unexpected symlink in the store"
mkdir -p "$sets" || fail "cannot create $sets"
dest="$sets/$id"
[ ! -L "$dest" ] || fail "unexpected symlink at $id"
if [ -f "$dest/SHA256SUMS" ] && [ ! -L "$dest/SHA256SUMS" ] &&
   [ "$id" = "$(checksum "$dest/SHA256SUMS")" ] && verify_manifest "$dest"; then
    echo "Dongle set $id already verified"
    "$bb" df -k "$store"
    exit 0
fi
[ ! -d "$dest" ] || rm -rf "$dest" || fail "cannot remove the incomplete set $id"
mkdir -p "$dest/fw" || fail "cannot create $dest"
# copy in manifest order; firmware paths keep their /lib/firmware layout
while read -r hash name extra; do
    case "$name" in
        */*) mkdir -p "$dest/${name%/*}" ;;
    esac
    cp "$source/$name" "$dest/$name" || fail "cannot copy $name"
done < "$source/SHA256SUMS"
verify_manifest "$dest" || fail "the staged set does not verify"
"$bb" sync || fail "sync failed"
cp "$source/SHA256SUMS" "$dest/SHA256SUMS" || fail "cannot write the manifest"
"$bb" sync || fail "sync failed"
[ "$id" = "$(checksum "$dest/SHA256SUMS")" ] || fail "manifest readback differs"
"$bb" df -k "$store"
echo "Dongle set $id staged and verified on $target"
