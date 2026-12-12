#!/bin/sh
# Matter step 1: kernel plumbing only. No Matter code runs here.
#
#   matter_usb.sh zram     start the 10 MiB LZ4 zram swap (priority 100)
#   matter_usb.sh boot     zram, then the verified USB Matter pack (background)
#   matter_usb.sh eject    stop the step-2 hook, unmount the pack, swap off,
#                          unmount the USB data partition (safe eject)
#   matter_usb.sh status   one-line JSON state for the Web UI API
#
# The boot path is deliberately non-fatal: a missing, late, wrong or corrupt
# drive logs one line and leaves the hub running normally. Nothing from the
# removable drive is executed or mounted until its SHA-256 matches the hash
# pinned on mtd4 (/data/codex/matter-pack.sha256), and only /mnt/matter (the
# verified read-only SquashFS) is mounted without noexec. The USB data
# partition itself is always noexec,nosuid,nodev. USB swap is a raw partition
# with a valid swap signature only: a swap *file* on VFAT is never created.
#
# IPv6 is handled by offline_egress_guard.sh (link-local/multicast only), not
# here.

OFF_MARKER=${MATTER_OFF_MARKER:-/etc/melodious-off}
[ -f "$OFF_MARKER" ] && exit 0
PATH=${MATTER_PATH:-/data/codex/bin:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin}
export PATH
LOG=${MATTER_LOG:-/var/volatile/codex-init.log}
BB=${MATTER_BB:-/data/codex/bin/busybox-extra}
[ -x "$BB" ] || BB=busybox
K6LOOP=${MATTER_K6LOOP:-/data/codex/bin/k6-loop}
# The storage modules (usb-storage, scsi, sd, ext4, vfat) live in the verified
# dongle set on mtd5, not in core: usb_port_service.sh loads that group (and
# switches the OTG port to host mode inside the same call).
USB_PORT=${MATTER_USB_PORT:-/data/codex/usb_port_service.sh}
# The busybox-extra this image ships has no mount/losetup applets (and the
# hub's stock /bin/mount is 2.6.31). Matter mounts use the real system tools;
# on test rigs MATTER_MOUNT/MATTER_UMOUNT can substitute.
MOUNT=${MATTER_MOUNT:-/bin/mount}
UMOUNT=${MATTER_UMOUNT:-/bin/umount}
PACK_HASH_FILE=${MATTER_PACK_HASH_FILE:-/data/codex/matter-pack.sha256}
PACK_FILE_REL=${MATTER_PACK_FILE_REL:-matter/matter-bridge.sqfs}
USB_MNT=${MATTER_USB_MNT:-/mnt/usb}
PACK_MNT=${MATTER_PACK_MNT:-/mnt/matter}
DATA_DEV=${MATTER_DATA_DEV:-/dev/sda1}
WAIT_SECONDS=${MATTER_WAIT_SECONDS:-20}
HOOK=${MATTER_HOOK:-/data/codex/matter_hook.sh}
HOOK_PID=${MATTER_HOOK_PID:-/var/run/codex-matter-hook.pid}
STATE=${MATTER_STATE:-/var/run/codex-matter-usb.state}
ZRAM_SYS=${MATTER_ZRAM_SYS:-/sys/block/zram0}
ZRAM_DEV=${MATTER_ZRAM_DEV:-/dev/zram0}
ZRAM_BYTES=${MATTER_ZRAM_BYTES:-10485760}
ZRAM_PRIORITY=${MATTER_ZRAM_PRIORITY:-100}
USB_SWAP_PRIORITY=${MATTER_USB_SWAP_PRIORITY:-10}
EJECTED=${MATTER_EJECTED:-/var/run/codex-matter-ejected}

log() { echo "$(date) matter usb: $*" >> "$LOG" 2>/dev/null || true; }

is_k6() { case "$(uname -r 2>/dev/null)" in 6.*) return 0 ;; *) return 1 ;; esac; }

mounted_at() { "$BB" grep -q " $1 " /proc/mounts 2>/dev/null; }

swap_active() { "$BB" grep -q "^$1 " /proc/swaps 2>/dev/null; }

# ---------------------------------------------------------------------------
# zram
# ---------------------------------------------------------------------------
start_zram() {
    is_k6 || return 0
    [ -d "$ZRAM_SYS" ] || { log "zram0 is unavailable; no compressed swap"; return 1; }
    swap_active "$ZRAM_DEV" && return 0
    # lz4 is the only backend built into this image. Setting it is harmless
    # when it is already the default.
    if [ -w "$ZRAM_SYS/comp_algorithm" ]; then
        "$BB" grep -qw lz4 "$ZRAM_SYS/comp_algorithm" 2>/dev/null &&
            echo lz4 > "$ZRAM_SYS/comp_algorithm" 2>/dev/null || true
    fi
    [ -w "$ZRAM_SYS/disksize" ] || { log "zram0 cannot be sized; no compressed swap"; return 1; }
    echo "$ZRAM_BYTES" > "$ZRAM_SYS/disksize" 2>/dev/null ||
        { log "zram0 disksize failed; no compressed swap"; return 1; }
    "$BB" mkswap "$ZRAM_DEV" >/dev/null 2>&1 ||
        { log "zram0 mkswap failed; no compressed swap"; return 1; }
    "$BB" swapon -p "$ZRAM_PRIORITY" "$ZRAM_DEV" >/dev/null 2>&1 ||
        { log "zram0 swapon failed; no compressed swap"; return 1; }
    log "zram0: ${ZRAM_BYTES} bytes, lz4, swap priority $ZRAM_PRIORITY"
    return 0
}

# ---------------------------------------------------------------------------
# USB pack
# ---------------------------------------------------------------------------
read_pack_hash() {
    _line=$("$BB" sed -n '1p' "$PACK_HASH_FILE" 2>/dev/null)
    _hash=${_line%% *}
    case "$_hash" in
        *[!0-9a-f]*|'') return 1 ;;
    esac
    [ "${#_hash}" -eq 64 ] || return 1
    echo "$_hash"
}

find_usb_swap() {
    # A raw partition with a real swap signature. Never a file on VFAT.
    # BusyBox blkid takes no options (unlike util-linux -p/-s/-o): it prints
    # "DEV: UUID=... TYPE=..." for the device it is given, so test for the
    # swap type in that output.
    _skip=$1
    for _dev in /dev/sd?[0-9]*; do
        [ -b "$_dev" ] || continue
        [ "$_dev" = "$_skip" ] && continue
        swap_active "$_dev" && continue
        case "$("$BB" blkid "$_dev" 2>/dev/null)" in
            *'TYPE="swap"'*|*TYPE=swap*) ;;
            *) continue ;;
        esac
        echo "$_dev"
        return 0
    done
    return 1
}

enable_usb_swap() {
    _swap=$(find_usb_swap "$1") || return 0
    if "$BB" swapon -p "$USB_SWAP_PRIORITY" "$_swap" >/dev/null 2>&1; then
        echo "$_swap" >> "$STATE.swap"
        log "USB swap $_swap enabled at priority $USB_SWAP_PRIORITY"
    fi
    return 0
}

start_hook() {
    # Step 2 installs this hook. Until then the pack is mounted and nothing
    # from it is started.
    [ -x "$HOOK" ] || { log "pack ready; no step-2 hook installed"; return 0; }
    if [ -f "$HOOK_PID" ] && kill -0 "$(cat "$HOOK_PID" 2>/dev/null)" 2>/dev/null; then
        return 0
    fi
    "$BB" setsid "$HOOK" >> "$LOG" 2>&1 < /dev/null &
    echo $! > "$HOOK_PID" 2>/dev/null || true
    log "step-2 hook started"
}

stop_hook() {
    [ -f "$HOOK_PID" ] || return 0
    _pid=$(cat "$HOOK_PID" 2>/dev/null)
    rm -f "$HOOK_PID"
    case "$_pid" in ''|*[!0-9]*) return 0 ;; esac
    kill -0 "$_pid" 2>/dev/null || return 0
    kill "$_pid" 2>/dev/null || true
    _n=0
    while [ "$_n" -lt 10 ] && kill -0 "$_pid" 2>/dev/null; do
        sleep 1
        _n=$((_n + 1))
    done
    kill -0 "$_pid" 2>/dev/null && kill -9 "$_pid" 2>/dev/null || true
}

fail_once() {
    # Exactly one log line for a missing/late/wrong/failing drive.
    log "$1"
    exit 0
}

start_usb() {
    is_k6 || return 0
    [ -f "$EJECTED" ] && return 0
    if [ ! -f "$PACK_HASH_FILE" ]; then
        log "no $PACK_HASH_FILE; Matter pack not configured"
        return 0
    fi
    _expected=$(read_pack_hash) || fail_once "invalid Matter pack hash on mtd4"
    if [ ! -x "$K6LOOP" ]; then
        fail_once "no $K6LOOP; Matter pack not mounted"
    fi
    # Load the USB storage modules (and switch the OTG port to host when the
    # presence of the pack hash says Matter is configured). Never fatal.
    [ -x "$USB_PORT" ] && "$USB_PORT" load storage >/dev/null 2>&1 || true
    _n=0
    while [ "$_n" -lt "$WAIT_SECONDS" ]; do
        [ -b "$DATA_DEV" ] && break
        sleep 1
        _n=$((_n + 1))
    done
    [ -b "$DATA_DEV" ] || fail_once "no USB data partition within ${WAIT_SECONDS}s; Matter stays off"

    "$BB" mkdir -p "$USB_MNT" "$PACK_MNT" 2>/dev/null
    if mounted_at "$USB_MNT"; then
        fail_once "$USB_MNT is already mounted"
    fi
    if ! "$MOUNT" -t ext4 -o ro,noexec,nosuid,nodev "$DATA_DEV" "$USB_MNT" 2>/dev/null &&
       ! "$MOUNT" -t vfat -o ro,noexec,nosuid,nodev "$DATA_DEV" "$USB_MNT" 2>/dev/null; then
        fail_once "cannot mount $DATA_DEV at $USB_MNT"
    fi

    _pack="$USB_MNT/$PACK_FILE_REL"
    if [ ! -f "$_pack" ] || [ -L "$_pack" ]; then
        "$UMOUNT" "$USB_MNT" 2>/dev/null || true
        fail_once "$PACK_FILE_REL is missing on the USB data partition"
    fi
    _actual=$("$BB" sha256sum "$_pack" 2>/dev/null)
    _actual=${_actual%% *}
    if [ "$_actual" != "$_expected" ]; then
        "$UMOUNT" "$USB_MNT" 2>/dev/null || true
        fail_once "Matter pack SHA-256 mismatch; refusing to mount it"
    fi

    _loop=$("$K6LOOP" attach "$_pack" 2>/dev/null) || {
        "$UMOUNT" "$USB_MNT" 2>/dev/null || true
        fail_once "cannot attach the verified Matter pack"
    }
    if ! "$MOUNT" -t squashfs -o ro,nosuid,nodev "$_loop" "$PACK_MNT" 2>/dev/null; then
        "$K6LOOP" detach "$_loop" 2>/dev/null || true
        "$UMOUNT" "$USB_MNT" 2>/dev/null || true
        fail_once "cannot mount the verified Matter pack"
    fi

    rm -f "$STATE" "$STATE.swap"
    {
        echo "data_dev=$DATA_DEV"
        echo "usb_mnt=$USB_MNT"
        echo "pack_mnt=$PACK_MNT"
        echo "loop=$_loop"
    } > "$STATE" 2>/dev/null || true
    log "Matter pack verified on $DATA_DEV and mounted read-only at $PACK_MNT"
    enable_usb_swap "$DATA_DEV"
    start_hook
    return 0
}

# ---------------------------------------------------------------------------
# safe eject
# ---------------------------------------------------------------------------
eject() {
    _failed=0
    stop_hook
    if mounted_at "$PACK_MNT"; then
        "$UMOUNT" "$PACK_MNT" 2>/dev/null || _failed=1
    fi
    _loop=$("$BB" sed -n 's/^loop=//p' "$STATE" 2>/dev/null)
    if [ -n "$_loop" ]; then
        "$K6LOOP" detach "$_loop" 2>/dev/null || true
    fi
    # Only the USB swap partition: zram stays up for the rest of the hub.
    if [ -f "$STATE.swap" ]; then
        while read -r _swap; do
            [ -n "$_swap" ] || continue
            "$BB" swapoff "$_swap" >/dev/null 2>&1 || _failed=1
        done < "$STATE.swap"
    fi
    if mounted_at "$USB_MNT"; then
        "$UMOUNT" "$USB_MNT" 2>/dev/null || _failed=1
    fi
    rm -f "$STATE" "$STATE.swap"
    : > "$EJECTED" 2>/dev/null || true
    if [ "$_failed" = 0 ]; then
        log "safe eject complete"
        echo '{"ok":true}'
        return 0
    fi
    log "safe eject incomplete"
    echo '{"ok":false,"error":"safe eject incomplete"}'
    return 1
}

status() {
    _configured=false; [ -f "$PACK_HASH_FILE" ] && _configured=true
    _zram=false; swap_active "$ZRAM_DEV" && _zram=true
    _mounted=false; mounted_at "$PACK_MNT" && _mounted=true
    _usb=false; mounted_at "$USB_MNT" && _usb=true
    _hook=stopped
    if [ -f "$HOOK_PID" ] && kill -0 "$(cat "$HOOK_PID" 2>/dev/null)" 2>/dev/null; then
        _hook=running
    fi
    _swap=""
    [ -f "$STATE.swap" ] && _swap=$("$BB" sed -n '1p' "$STATE.swap" 2>/dev/null)
    printf '{"ok":true,"configured":%s,"zram":%s,"usb_mounted":%s,"pack_mounted":%s,"hook":"%s","usb_swap":"%s"}\n' \
        "$_configured" "$_zram" "$_usb" "$_mounted" "$_hook" "$_swap"
}

case "${1:-}" in
    zram) start_zram ;;
    boot)
        rm -f "$EJECTED" 2>/dev/null || true
        start_zram || true
        start_usb
        ;;
    start) rm -f "$EJECTED" 2>/dev/null || true; start_usb ;;
    eject|safe-eject) eject ;;
    status) status ;;
    *) echo "usage: $0 zram|boot|start|eject|status" >&2; exit 2 ;;
esac