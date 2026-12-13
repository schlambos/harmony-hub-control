#!/bin/sh
# hub-vm: boot Hub 1's real flash (copies) as a whole virtual hub under
# qemu-system-mips (Malta). The VM runs the hub's own BusyBox, init scripts,
# engine and Dropbear on emulated MTD flash at the real partition sizes, so
# /data and /cache start at Hub 1's real fill level.
#
#   sh tools/hub-vm/run.sh [--reset] [--kernel 2631|618] [--ram 64|32]
#                          [--mode phram|ide] [--stub-hal] [--foreground] [--name NAME]
#   sh tools/hub-vm/run.sh --stop [--name NAME]
#
# Defaults: --kernel 2631 --ram 64 --mode phram. --reset recopies the flash image (the
# originals in the backup are never written). Without --reset an existing
# work image is reused, so installs survive across boots of the same name.
#
# Network is QEMU user-mode networking only, bound to 127.0.0.1: SSH on
# $HUBVM_SSH_PORT (default 12222), web UI on $HUBVM_WEB_PORT (default
# 18080). Nothing is bridged to the LAN and nothing can reach Logitech:
# the guest net is 10.0.2.0/24 with the host at 10.0.2.2, and the Melodious
# cloud blocker inside the guest applies as on a real hub.
#
# Modes:
#   phram  flash image loaded into guest RAM by QEMU -device loader and
#          split by the stock mtdparts (Path B's proven QEMU recipe).
#          Guest RAM is carved with mem= so --ram 32/64 is the guest's real
#          RAM; QEMU itself is started with -m 256 to hold phram at 128M.
#          Writes live in guest RAM: they survive guest reboots only if
#          QEMU does not reload the loader file on reset (see README).
#   ide    hybrid: RO squashfs root from phram (squashfs on a
#          block2mtd-backed mtdblock hangs), data/cache/mfg from an IDE
#          disk via block2mtd. Writes persist in the work image file
#          across reboots and QEMU restarts.
#
# Missing flash dump -> SKIP (exit 0), like tools/engine-boot-test: CI has
# no firmware. A missing kernel is an error: run build-kernel.sh first.
set -eu

HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
REPO_ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)
QEMU=${QEMU:-qemu-system-mips}
SSH_PORT=${HUBVM_SSH_PORT:-12222}
WEB_PORT=${HUBVM_WEB_PORT:-18080}
KERNEL_SEL=${HUBVM_KERNEL:-2631}
RAM=64
MODE=phram
NAME=default
RESET=0
FOREGROUND=0
STOP=0
EXTRA_CMDLINE=""

while [ "$#" -gt 0 ]; do
    case $1 in
        --reset) RESET=1; shift ;;
        --kernel) KERNEL_SEL=$2; shift 2 ;;
        --ram) RAM=$2; shift 2 ;;
        --mode) MODE=$2; shift 2 ;;
        --name) NAME=$2; shift 2 ;;
        --stub-hal) EXTRA_CMDLINE="$EXTRA_CMDLINE hubvm_stubs"; shift ;;
        --debug-shell) EXTRA_CMDLINE="$EXTRA_CMDLINE hubvm_debugshell"; shift ;;
        --foreground) FOREGROUND=1; shift ;;
        --stop) STOP=1; shift ;;
        *) echo "usage: $0 [--reset] [--kernel 2631|618] [--ram 64|32] [--mode phram|ide] [--stub-hal] [--debug-shell] [--foreground] [--name NAME] | --stop" >&2; exit 2 ;;
    esac
done

WORK="$HERE/work/$NAME"
mkdir -p "$WORK"

if [ "$STOP" -eq 1 ]; then
    if [ -f "$WORK/qemu.pid" ]; then
        kill "$(cat "$WORK/qemu.pid")" 2>/dev/null || true
        echo "stopped hub-vm $NAME (pid $(cat "$WORK/qemu.pid"))"
    else
        echo "hub-vm $NAME is not running (no $WORK/qemu.pid)"
    fi
    exit 0
fi

case "$KERNEL_SEL" in
    2631) KERNEL="$HERE/out/vmlinux-hubvm-2631" ;;
    618) KERNEL="$HERE/out/vmlinux-hubvm" ;;
    *) echo "FAIL: --kernel must be 2631 or 618" >&2; exit 2 ;;
esac
if [ ! -f "$KERNEL" ]; then
    echo "FAIL: $KERNEL missing; build it first: sh tools/hub-vm/build-kernel.sh --kernel $KERNEL_SEL" >&2
    exit 1
fi
command -v "$QEMU" >/dev/null 2>&1 || { echo "SKIP: $QEMU not found; the virtual hub was not booted" ; exit 0; }

FLASH_DIR=""
for candidate in "${HUB1_FLASH_DIR:-}" "$REPO_ROOT/../hub1-flash-backup-2026-12-07" \
                 "$HOME/Repos/harmony/hub1-flash-backup-2026-12-07"; do
    [ -n "$candidate" ] || continue
    if [ -f "$candidate/mtd3.bin" ] && [ -f "$candidate/mtd4.bin" ] && [ -f "$candidate/mtd5.bin" ]; then
        FLASH_DIR=$(CDPATH= cd -- "$candidate" && pwd)
        break
    fi
done
if [ -z "$FLASH_DIR" ]; then
    echo "SKIP: Hub 1 flash dump not present (../hub1-flash-backup-2026-12-07 or \$HUB1_FLASH_DIR); the virtual hub was not booted"
    exit 0
fi

FLASH_IMG="$WORK/flash.bin"
if [ "$RESET" -eq 1 ] || [ ! -f "$FLASH_IMG" ]; then
    if [ -f "$FLASH_DIR/SHA256SUMS.txt" ]; then
        (CDPATH= cd -- "$FLASH_DIR" && shasum -a 256 -c --quiet SHA256SUMS.txt) \
            || { echo "FAIL: flash dump checksum mismatch in $FLASH_DIR" >&2; exit 1; }
    fi
    echo "copying Hub 1 flash -> $FLASH_IMG (originals untouched)"
    cat "$FLASH_DIR"/mtd0.bin "$FLASH_DIR"/mtd1.bin "$FLASH_DIR"/mtd2.bin \
        "$FLASH_DIR"/mtd3.bin "$FLASH_DIR"/mtd4.bin "$FLASH_DIR"/mtd5.bin \
        "$FLASH_DIR"/mtd6.bin > "$FLASH_IMG.tmp"
    mv "$FLASH_IMG.tmp" "$FLASH_IMG"
fi

# Stock partition layout (hub1-inventory.log): u-boot 64k, kernel 960k,
# kernel2 960k, root (squashfs) 4096k ro, data (jffs2) 5120k, cache
# (jffs2) 5120k, mfg 64k ro. 16 MiB total.
MTDPARTS="64k(u-boot)ro,960k(kernel),960k(kernel2),4096k(root)ro,5120k(data),5120k(cache),64k(mfg)ro"
# RAM calibration for --ram 32 (#453/#502): the installers measure usable
# RAM as MemFree + Inactive(file) + SReclaimable. Real 32 MB hubs: #453
# ram_free_bytes=5513216 (5384 kB; required 6744708 ->
# BLOCKED_ROLLBACK_CAPACITY), #502 meminfo sums to 9000 kB at MemTotal
# 30036 kB. At mem=32M a settled (engine-warm) VM measures ~13000 kB
# usable (MemTotal 28708 kB; smaller kernel/residents leave idle pages
# as credited file cache). Map --ram 32 to mem=23M: MemTotal reads
# ~19500 kB and the settled sum reads ~4400 kB — at/below the real band.
# Known remaining gap: rc2 measures RAM after staging ~4.5 MB to tmpfs,
# and in the VM that allocation OOM-kills residents (engine included),
# freeing anon pages that inflate rc2's measurement to ~6900 kB ->
# ALLOWED, where real hubs refuse. The VM is therefore still more
# generous than a real 32 MB hub at rc2's measurement point, despite
# the lower settled sum; replay.sh reports this honestly (see README).
# --ram 64 passes through unchanged.
KERNEL_MEM=$RAM
[ "$RAM" = "32" ] && KERNEL_MEM=23
case "$MODE" in
    phram)
        QEMU_MEM=256
        CMDLINE="console=ttyS0 mem=${KERNEL_MEM}M@0 phram.phram=nor,0x8000000,16Mi,64ki mtdparts=nor:$MTDPARTS$EXTRA_CMDLINE"
        MODE_ARGS="-device loader,file=$FLASH_IMG,addr=0x8000000,force-raw=on"
        ;;
    ide)
        # Hybrid: the RO squashfs root comes from phram (squashfs on a
        # block2mtd-backed mtdblock hangs in blk-mq — Path B's QEMU note,
        # reproduced here), while data/cache/mfg come from the IDE disk
        # via block2mtd so writes persist in the work image. Both devices
        # expose only their slices (offsets in KiB: root@1984k, data@6080k,
        # cache@11200k, mfg@16320k); the pivot helper finds partitions by
        # mtdparts label, so the different numbering does not matter.
        # block2mtd's third parameter is the MTD label ("nor").
        QEMU_MEM=256
        # One mtdparts= parameter (--setup keeps only the last): the
        # parser accepts ';'-separated per-device specs in a single value.
        CMDLINE="console=ttyS0 mem=${KERNEL_MEM}M@0 phram.phram=nor0,0x8000000,16Mi,64ki block2mtd.block2mtd=/dev/sda,65536,nor mtdparts=nor0:4096k@1984k(root)ro;nor:5120k@6080k(data),5120k@11200k(cache),64k@16320k(mfg)ro$EXTRA_CMDLINE"
        MODE_ARGS="-device loader,file=$FLASH_IMG,addr=0x8000000,force-raw=on -drive file=$FLASH_IMG,format=raw,if=ide,index=0"
        ;;
    *) echo "FAIL: --mode must be phram or ide" >&2; exit 1 ;;
esac
# QEMU Malta accepts at most 255 characters of command line.
if [ "${#CMDLINE}" -gt 255 ]; then
    echo "FAIL: kernel command line is ${#CMDLINE} characters (Malta limit 255): $CMDLINE" >&2
    exit 1
fi

rm -f "$WORK/qemu.pid" "$WORK/monitor.sock"
SERIAL_LOG="$WORK/serial.log"
: > "$SERIAL_LOG"

# shellcheck disable=SC2086
set -- "$QEMU" -M malta -cpu 24Kc -m "$QEMU_MEM" -display none -vga none \
    -netdev user,id=n0,hostfwd=tcp:127.0.0.1:$SSH_PORT-:22,hostfwd=tcp:127.0.0.1:$WEB_PORT-:8080 \
    -device pcnet,netdev=n0,romfile= \
    -kernel "$KERNEL" -append "$CMDLINE" $MODE_ARGS

if [ "$FOREGROUND" -eq 1 ]; then
    echo "hub-vm $NAME: ram=${RAM}M mode=$MODE ssh=127.0.0.1:$SSH_PORT web=http://127.0.0.1:$WEB_PORT (Ctrl-A x quits)"
    exec "$@" -serial stdio -monitor none
fi

nohup "$@" -serial file:"$SERIAL_LOG" \
    -monitor unix:"$WORK/monitor.sock",server,nowait \
    -pidfile "$WORK/qemu.pid" -daemonize

echo "hub-vm $NAME booting (kernel=$KERNEL_SEL ram=${RAM}M mode=$MODE)"
echo "  web:  http://127.0.0.1:$WEB_PORT"
echo "  ssh:  ssh -p $SSH_PORT root@127.0.0.1"
echo "  log:  $SERIAL_LOG"
echo "  stop: sh tools/hub-vm/run.sh --stop --name $NAME"
printf "waiting for the web UI"
i=0
while [ "$i" -lt 120 ]; do
    if curl -sf -o /dev/null --max-time 2 "http://127.0.0.1:$WEB_PORT/" 2>/dev/null; then
        echo " — up."
        exit 0
    fi
    printf "."
    i=$((i + 1))
    sleep 1
done
echo " — web UI did not answer in 120s; serial log tail:" >&2
tail -n 40 "$SERIAL_LOG" >&2 2>/dev/null || true
exit 1
