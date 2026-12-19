#!/bin/sh
# Provision the mtd2 recovery SSH fallback key on the Layout R store.
#
#   k6-stage stage-recovery-key.sh /path/to/authorized_keys.pub
#
# Run after the final Layout R boot, over the migrated mtd4 SSH login, with
# the public key that authenticated the migration. The key is copied to
# mtd5:/kernel6/recovery/authorized_keys (mode 0600, temporary file plus
# rename, sync, byte readback) so recovery SSH keeps working when mtd4 is
# blank or erased; recovery-init.sh already reads that path as its second
# key source. Until this succeeds the hub's recovery is intentionally
# HTTP-only: migration is not complete until the key is provisioned.
#
# Only public keys are copied. A private key, a missing source, or any line
# that is not an OpenSSH public key is refused, and no new identity is ever
# generated here.
#
# RECOVERY_KEY_ROOT overrides the mounted store root (the script does not
# mount anything then); tests use it, and so can an orchestrator that has
# already mounted the store read-write.
set -eu
umask 077
export LC_ALL=C
bb=${BUSYBOX:-/bin/busybox}

fail() {
    echo "Recovery key provisioning stopped: $*" >&2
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

src=${1:-${RECOVERY_KEY_SRC:-}}
[ -n "$src" ] || fail "expected the public key file that authenticated the migration"
[ ! -L "$src" ] || fail "$src is a symlink; provisioning refuses to follow it"
source=$("$bb" realpath "$src") || fail "cannot resolve $src"
[ -f "$source" ] && [ ! -L "$source" ] || fail "$source is not a regular file"
[ -s "$source" ] || fail "$source is empty"

if "$bb" grep -q "PRIVATE KEY" "$source"; then
    fail "refusing to copy a private key; pass the public key that authenticated the migration"
fi
key_types='ssh-ed25519|ssh-rsa|ecdsa-sha2-nistp256|ecdsa-sha2-nistp384|ecdsa-sha2-nistp521|sk-ssh-ed25519@openssh.com|sk-ecdsa-sha2-nistp256@openssh.com'
"$bb" grep -Eq "^($key_types) " "$source" ||
    fail "no OpenSSH public key line in $source"
bad=$("$bb" grep -Ev "^($key_types) " "$source" | "$bb" grep -Ev '^(#.*)?$' || true)
[ -z "$bad" ] || fail "$source contains lines that are not OpenSSH public keys"

want=$(checksum "$source") || fail "cannot hash $source"

root=${RECOVERY_KEY_ROOT:-}
mounted=0
store=""
cleanup() {
    status=$?
    trap - EXIT
    if [ "$mounted" -eq 1 ]; then
        umount "$store" || status=1
        "$bb" rmdir "$store" || status=1
    fi
    exit "$status"
}
trap cleanup EXIT
trap 'exit 1' HUP INT TERM

if [ -z "$root" ]; then
    # Writes flash: run under k6-stage's private mount namespace.
    if [ -r /proc/self/ns/mnt ]; then
        [ "$("$bb" readlink /proc/self/ns/mnt)" != "$("$bb" readlink /proc/1/ns/mnt)" ] ||
            fail "run this script with k6-stage"
    else
        [ "${K6_STAGE_NS:-}" = 1 ] || fail "run this script with k6-stage"
    fi
    mtd_idx=$(find_mtd_by_label store cache) || fail "store/cache MTD partition not found in /proc/mtd"
    if [ -r "/sys/class/mtd/mtd${mtd_idx}/flags" ]; then
        _flags=$(cat "/sys/class/mtd/mtd${mtd_idx}/flags")
        [ "$((_flags & 0x400))" -ne 0 ] || fail "the running kernel marks mtd${mtd_idx} (store) read-only"
    fi
    exec 9</tmp
    "$bb" flock -n 9 || fail "another staging operation is running"
    store=$("$bb" mktemp -d /tmp/k6-store.XXXXXX) || fail "cannot create a mount point"
    store=$("$bb" realpath "$store") || fail "cannot resolve the mount point"
    mount -t jffs2 -o rw,nodev,nosuid,noexec "/dev/mtdblock${mtd_idx}" "$store" ||
        fail "cannot mount the store"
    mounted=1
    "$bb" grep -q "^/dev/mtdblock${mtd_idx} $store jffs2 rw," /proc/mounts ||
        fail "the store mount is not writable"
    root=$store
fi

dest_dir="$root/kernel6/recovery"
[ ! -L "$root/kernel6" ] && [ ! -L "$dest_dir" ] || fail "unexpected symlink on the store"
mkdir -p "$dest_dir" || fail "cannot create $dest_dir"
dest="$dest_dir/authorized_keys"
[ ! -L "$dest" ] || fail "unexpected symlink at $dest"

tmp="$dest_dir/.authorized_keys.new"
cp "$source" "$tmp" || fail "cannot copy the public key onto the store"
chmod 600 "$tmp" || fail "cannot set mode 0600 on the staged key"
[ "$(checksum "$tmp")" = "$want" ] || { rm -f "$tmp"; fail "the staged key does not verify"; }
"$bb" sync || fail "sync failed"
mv "$tmp" "$dest" || { rm -f "$tmp"; fail "cannot publish authorized_keys"; }
"$bb" sync || fail "sync failed"
[ "$(checksum "$dest")" = "$want" ] || fail "the published authorized_keys does not verify"
mode=$("$bb" stat -c %a "$dest" 2>/dev/null || "$bb" stat -f %Lp "$dest" 2>/dev/null || echo "?")
[ "$mode" = "600" ] || fail "authorized_keys has mode $mode, expected 600"
echo "Recovery authorized_keys provisioned on the store (mtd5:/kernel6/recovery/authorized_keys, mode 0600, verified)"
