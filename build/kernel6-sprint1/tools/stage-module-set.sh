#!/bin/sh
# Run with k6-stage, in a private mount namespace. The input is an unpacked
# build.sh module set, named after its SHA256SUMS. Only mtd5 is changed on flash.
# Runs under Hub 2's stock BusyBox 1.13 ash, which does not stop on a failed
# subshell under set -e, and with busybox-extra, whose sha256sum has no -c:
# every step that matters checks its own result.
set -eu
umask 077
export LC_ALL=C
bb=${BUSYBOX:-/data/codex/bin/busybox-extra}

fail() {
    echo "Module staging stopped: $*" >&2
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

# verify_set DIR MANIFEST: every file named in MANIFEST has its hash in DIR.
verify_set() {
    verified=0
    while read -r hash name extra; do
        [ -z "$extra" ] && [ -f "$1/$name" ] && [ ! -L "$1/$name" ] || return 1
        [ "$(checksum "$1/$name")" = "$hash" ] || return 1
        verified=$((verified + 1))
    done < "$2"
    [ "$verified" -gt 0 ]
}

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
verify_set "$source" "$source/SHA256SUMS" || fail "input files do not match SHA256SUMS"

# Sprint 2 (A1): never stage 6.18 for a 32 MB hub until its RAM fit is measured.
mem_kb=0
while read -r _k _v _rest; do [ "$_k" = "MemTotal:" ] && mem_kb=$_v; done < /proc/meminfo
case "$mem_kb" in ''|*[!0-9]*) mem_kb=0 ;; esac
[ "$mem_kb" -ge 40000 ] ||
    fail "refusing to stage Linux 6.18 on a 32 MB hub (MemTotal ${mem_kb} kB); 32 MB support is unmeasured"
# Sprint 2 (A4): /proc/self/ns/mnt does not exist on the stock 2.6.31 kernel. There,
# k6-stage proves the private namespace with K6_STAGE_NS instead (it unshares before
# exec, exactly as on 6.18); on newer kernels the namespace links must differ.
if [ -r /proc/self/ns/mnt ]; then
    self_ns=$("$bb" readlink /proc/self/ns/mnt)
    init_ns=$("$bb" readlink /proc/1/ns/mnt)
    [ "$self_ns" != "$init_ns" ] || fail "run this script with k6-stage"
else
    [ "${K6_STAGE_NS:-}" = 1 ] || fail "run this script with k6-stage"
fi
mtd_idx=$(find_mtd_by_label store cache) || fail "store/cache MTD partition not found in /proc/mtd"
device="/dev/mtdblock${mtd_idx}"
if [ -r "/sys/class/mtd/mtd${mtd_idx}/size" ]; then
    mtd_sz=$(cat "/sys/class/mtd/mtd${mtd_idx}/size")
    case "$mtd_sz" in ''|*[!0-9]*) fail "mtd${mtd_idx} has invalid size" ;; esac
    [ "$mtd_sz" -ge 1048576 ] && [ "$((mtd_sz % 65536))" -eq 0 ] ||
        fail "mtd${mtd_idx} size ${mtd_sz} is not a valid 64 KiB-aligned store partition"
fi
if [ -r "/sys/class/mtd/mtd${mtd_idx}/flags" ]; then
    flags=$(cat "/sys/class/mtd/mtd${mtd_idx}/flags")
    [ "$((flags & 0x400))" -ne 0 ] || fail "the running kernel marks mtd${mtd_idx} read-only"
fi

# Lock the tmpfs directory inode (visible in every staging namespace) without
# leaving a stale lock file or accepting a symlink from /tmp.
exec 9</tmp
"$bb" flock -n 9 || fail "another staging operation is running"
# On a stock hub /cache (mtd5) is already mounted by the stock system. That mount is
# outside this private namespace's control but harmless: our own mount below is private
# to the staging namespace and is the only one we write through (Sprint 2, A4).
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
# Stock /tmp is a symlink to /var/volatile/tmp; /proc/mounts lists the real path.
store=$("$bb" realpath "$store") || fail "cannot resolve the mount point"
mount -t jffs2 -o rw,nodev,nosuid,noexec "$device" "$store" || fail "cannot mount $device"
mounted=1
"$bb" grep -q "^$device $store jffs2 rw," /proc/mounts || fail "cache mount is not writable"

sets="$store/kernel6/sets"
[ ! -L "$store/kernel6" ] && [ ! -L "$sets" ] || fail "unexpected symlink in the cache store"
mkdir -p "$sets" || fail "cannot create $sets"
dest="$sets/$id"
[ ! -L "$dest" ] || fail "unexpected symlink at $id"
if [ -f "$dest/SHA256SUMS" ] && [ "$id" = "$(checksum "$dest/SHA256SUMS")" ] &&
    verify_set "$dest" "$dest/SHA256SUMS"; then
    echo "Module set $id already verified"
    "$bb" df -k "$store"
    exit 0
fi

# A cut may leave an unpublished set with this ID. Rebuild only that set
# from the checked input; other versions, even a damaged older one, stay put.
if [ -d "$dest" ]; then
    rm -rf "$dest" || fail "cannot remove the incomplete set $id"
fi
mkdir "$dest" || fail "cannot create $dest"
while read -r hash name; do
    for file in "$sets"/*/"$name"; do
        [ -f "$file" ] && [ ! -L "$file" ] || continue
        [ "$(checksum "$file")" = "$hash" ] || continue
        ln "$file" "$dest/$name"
        break
    done
    [ -f "$dest/$name" ] || cp "$source/$name" "$dest/$name" || fail "cannot copy $name"
done < "$source/SHA256SUMS"
# The manifest is the commit record. It is written only after the files
# have been checked against the input and synced, and checked again on boot.
verify_set "$dest" "$source/SHA256SUMS" || fail "staged files differ from the input"
echo "$verified files verified on the cache"
"$bb" sync || fail "sync failed"
cp "$source/SHA256SUMS" "$dest/SHA256SUMS" || fail "cannot write the manifest"
"$bb" sync || fail "sync failed"
[ "$(checksum "$dest/SHA256SUMS")" = "$id" ] || fail "manifest readback differs"
"$bb" df -k "$store"
echo "Module set $id staged and verified"
