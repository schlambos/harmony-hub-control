#!/bin/sh
# Stage a read-only SquashFS-xz pack (core or dongle) for the 6.18 hub.
#
#   stage-pack.sh [--target cache|data|usb] [--expect ID] [--name NAME] FILE.sqfs
#
# k6-stage passes exactly one argument to the script it runs, so the same options can be
# given in the environment instead: PACK_TARGET, PACK_EXPECT and PACK_NAME. A flag wins
# over its environment variable.
#   FILE.sqfs       the pack built by build.sh (out/k6s2-core.sqfs, out/k6s2-dongle.sqfs)
#   --target cache  mtd5  -> /kernel6/packs/<id>/<name>.sqfs   (default; next to stage-2)
#   --target data   mtd4  -> /data/kernel6/packs/<id>/<name>.sqfs (gated by the mtd4 floor)
#   --target usb    a mounted USB filesystem -> /mnt/usb-storage/kernel6/packs/<id>/<name>.sqfs
#   --expect ID     the trusted pack ID of the matching build: the SHA-256 of the pack file
#                   itself, which is what /init (CORE_PACK_ID) and usb_port_service.sh
#                   (DONGLE_PACK_ID) verify before mounting the pack read-only by loop.
#                   Default: /ram/codex-core-pack-id for --name core, and
#                   /ram/codex-dongle-pack-id for --name dongle (both written by /init from
#                   the values compiled into this image). Never taken from the file being
#                   staged, and never from removable media.
#   --name NAME     core or dongle (default: from the file name)
#
# The whole file is hashed and compared with the expected ID before a byte is written, and
# the copy is hashed again after it is written. A missing, mismatched, corrupt or interrupted
# staging leaves the previous pack in place and never touches core boot or networking.
set -eu
umask 077
export LC_ALL=C
bb=${BUSYBOX:-/bin/busybox}
# k6-stage passes exactly one argument to the script it runs, so the options can also come
# from the environment; a flag wins over its variable.
target=${PACK_TARGET:-cache}
expect=${PACK_EXPECT:-}
name=${PACK_NAME:-}

# mtd4 ("data") must keep this much free (README "Space and stock behavior").
DATA_FLOOR_KIB=1536
# mtd5 holds stage-2 + the packs; a pack staged here must leave room for JFFS2 garbage
# collection (448 KiB = 7 erase blocks; GC needs about 5). Lowered from 512 KiB by D18
# (2026-12-12) so every dongle family still fits after Matter step 1's kernel growth.
CACHE_FLOOR_KIB=448

fail() {
    echo "Pack staging stopped: $*" >&2
    exit 1
}

checksum() {
    result=$("$bb" sha256sum "$1") || return 1
    echo "${result%% *}"
}

# Locate an MTD partition by label in /proc/mtd so this script works on both the
# stock partition map ("cache"/"data") and Layout R ("store"/"data") without
# hardcoding fixed offsets or partition sizes.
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

while [ "$#" -gt 0 ]; do
    case "$1" in
        --target) [ "$#" -ge 2 ] || fail "--target needs cache, data or usb"; target=$2; shift 2 ;;
        --expect) [ "$#" -ge 2 ] || fail "--expect needs a pack ID"; expect=$2; shift 2 ;;
        --name)   [ "$#" -ge 2 ] || fail "--name needs core or dongle"; name=$2; shift 2 ;;
        -h|--help) sed -n '2,24p' "$0"; exit 0 ;;
        --) shift; break ;;
        -*) fail "unknown option $1" ;;
        *) break ;;
    esac
done
[ "$#" -eq 1 ] || fail "expected the pack file"
case "$target" in
    cache|data|usb) ;;
    *) fail "--target must be cache, data or usb" ;;
esac

# Never follow a link to the pack: the bytes staged must be the bytes that were named.
[ ! -L "$1" ] || fail "$1 is a symlink; staging refuses to follow it"
source=$("$bb" realpath "$1")
[ -f "$source" ] && [ ! -L "$source" ] || fail "$source is not a regular file"
base=${source##*/}
[ -n "$name" ] || name=${base%.sqfs}
case "$name" in
    core|dongle) ;;
    *) fail "--name must be core or dongle" ;;
esac

# The trusted ID: an explicit --expect, else what /init wrote from this image's own build.
if [ -z "$expect" ]; then
    marker=/ram/codex-core-pack-id
    [ "$name" = dongle ] && marker=/ram/codex-dongle-pack-id
    [ -r "$marker" ] || fail "no --expect and no $marker; pass the pack ID of the matching build"
    expect=$(cat "$marker")
fi
case "$expect" in
    *[!0-9a-f]*|"") fail "the expected pack ID is not a SHA-256" ;;
esac
[ "${#expect}" -eq 64 ] || fail "the expected pack ID is not a SHA-256"
[ "$(checksum "$source")" = "$expect" ] ||
    fail "$base does not hash to this build's pack ID $expect"

size_kib=$(( ($(wc -c < "$source") + 1023) / 1024 ))
echo "Pack $name $expect verified: $size_kib KiB"

# --- target: usb -------------------------------------------------------------
# No flash is touched and no private namespace is needed: this writes to a filesystem the
# user already mounted. Still verified before and after.
if [ "$target" = usb ]; then
    root=${USBPORT_STORAGE:-/mnt/usb-storage}
    "$bb" grep -q " $root " /proc/mounts || fail "$root is not mounted; mount the USB stick first"
    packs="$root/kernel6/packs"
    [ ! -L "$root/kernel6" ] && [ ! -L "$packs" ] || fail "unexpected symlink under $root"
    mkdir -p "$packs" || fail "cannot create $packs"
    dest="$packs/$expect"
    [ ! -L "$dest" ] || fail "unexpected symlink at $expect"
    if [ -f "$dest/$name.sqfs" ] && [ ! -L "$dest/$name.sqfs" ] &&
       [ "$(checksum "$dest/$name.sqfs")" = "$expect" ]; then
        echo "Pack $name $expect already verified on $root"
        exit 0
    fi
    mkdir -p "$dest" || fail "cannot create $dest"
    tmp="$dest/.$name.sqfs.new"
    cp "$source" "$tmp" || fail "cannot copy $base"
    [ "$(checksum "$tmp")" = "$expect" ] || { rm -f "$tmp"; fail "the copied pack does not verify"; }
    "$bb" sync || fail "sync failed"
    mv "$tmp" "$dest/$name.sqfs" || { rm -f "$tmp"; fail "cannot publish $base"; }
    "$bb" sync || fail "sync failed"
    [ "$(checksum "$dest/$name.sqfs")" = "$expect" ] || fail "the published pack does not verify"
    echo "Pack $name staged and verified on $root"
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
    rel=data/kernel6/packs
else
    mtd_idx=$(find_mtd_by_label store cache) || fail "store/cache MTD partition not found in /proc/mtd"
    check_mtd_writable "$mtd_idx" store
    device="/dev/mtdblock${mtd_idx}"
    rel=kernel6/packs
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
avail=$("$bb" df -k "$store" | awk 'NR == 2 { print $4 }') || fail "cannot read the free space"
if [ "$target" = data ]; then
    floor=$DATA_FLOOR_KIB
else
    floor=$CACHE_FLOOR_KIB
fi
[ "$avail" -gt "$((size_kib + floor))" ] ||
    fail "the target has ${avail} KiB free; this pack needs ${size_kib} KiB and must keep ${floor} KiB free"

packs="$store/$rel"
[ ! -L "${packs%/*}" ] && [ ! -L "$packs" ] || fail "unexpected symlink in the store"
mkdir -p "$packs" || fail "cannot create $packs"
dest="$packs/$expect"
[ ! -L "$dest" ] || fail "unexpected symlink at $expect"
if [ -f "$dest/$name.sqfs" ] && [ ! -L "$dest/$name.sqfs" ] &&
   [ "$(checksum "$dest/$name.sqfs")" = "$expect" ]; then
    echo "Pack $name $expect already verified"
    "$bb" df -k "$store"
    exit 0
fi
mkdir -p "$dest" || fail "cannot create $dest"
# The pack is published by rename, so a cut leaves either the old pack or nothing at all.
tmp="$dest/.$name.sqfs.new"
cp "$source" "$tmp" || fail "cannot copy $base"
[ "$(checksum "$tmp")" = "$expect" ] || { rm -f "$tmp"; fail "the copied pack does not verify"; }
"$bb" sync || fail "sync failed"
mv "$tmp" "$dest/$name.sqfs" || { rm -f "$tmp"; fail "cannot publish $base"; }
"$bb" sync || fail "sync failed"
[ "$(checksum "$dest/$name.sqfs")" = "$expect" ] || fail "the published pack does not verify"
"$bb" df -k "$store"
echo "Pack $name staged and verified on $target"
