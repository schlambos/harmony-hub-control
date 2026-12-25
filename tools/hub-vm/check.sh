#!/bin/sh
# hub-vm: targeted checks — boot the virtual hub, drive the real install and
# update paths, reboot it, and verify SSH + the web UI survive.
#
#   sh tools/hub-vm/check.sh [--kernel 2631|618] [--skip-install] [--keep-running]
#
# Env: HUBVM_KERNEL (2631|618, default 2631), HUBVM_MODE (phram|ide, default ide),
# HUBVM_RAM (64|32, default 64), HUBVM_WEB_PORT (default 8080: ...
# on the host it is given, so the QEMU forward must land there; bound to
# 127.0.0.1 only), HUBVM_SSH_PORT (12222), HUBVM_KEY (default
# ~/.ssh/harmony_owner_*), HUB_ZIP_RC3 (path to the published rc3 hub zip;
# searched in ../release-2.6.0-rc3/final/).
#
# SKIP (exit 0, no stages run) when the flash dump or QEMU is missing, so
# CI without firmware stays green. FAIL when the firmware is present but a
# stage fails. Each stage prints: STAGE <name> PASS|FAIL|SKIP <detail>.
set -u

HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
REPO_ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)
MODE="${HUBVM_MODE:-ide}"
KERNEL_SEL="${HUBVM_KERNEL:-2631}"
RAM="${HUBVM_RAM:-64}"
NAME="${HUBVM_NAME:-check}"
WEB_PORT="${HUBVM_WEB_PORT:-8080}"
SSH_PORT="${HUBVM_SSH_PORT:-12222}"
KEY="${HUBVM_KEY:-}"
SKIP_INSTALL=0
KEEP_RUNNING=0
while [ "$#" -gt 0 ]; do
    case $1 in
        --kernel) KERNEL_SEL=$2; shift 2 ;;
        --skip-install) SKIP_INSTALL=1; shift ;;
        --keep-running) KEEP_RUNNING=1; shift ;;
        *) echo "usage: $0 [--kernel 2631|618] [--skip-install] [--keep-running]" >&2; exit 2 ;;
    esac
done
case "$KERNEL_SEL" in
    2631) KERNEL_BIN="$HERE/out/vmlinux-hubvm-2631" ;;
    618) KERNEL_BIN="$HERE/out/vmlinux-hubvm" ;;
    *) echo "FAIL: --kernel must be 2631 or 618" >&2; exit 2 ;;
esac

WORK="$HERE/work/$NAME"
KH="$WORK/known_hosts"
mkdir -p "$WORK"

stage() { echo "STAGE $1 $2 $3"; }

# --- preflight: SKIP cleanly without firmware/QEMU/kernel -----------------
FLASH_DIR=""
for candidate in "${HUB1_FLASH_DIR:-}" "$REPO_ROOT/../hub1-flash-backup-2026-12-07" \
                 "$HOME/Repos/harmony/hub1-flash-backup-2026-12-07"; do
    [ -n "$candidate" ] || continue
    if [ -f "$candidate/mtd4.bin" ]; then FLASH_DIR=$candidate; break; fi
done
if [ -z "$FLASH_DIR" ]; then
    echo "SKIP: Hub 1 flash dump not present; the virtual hub was not booted"
    exit 0
fi
if ! command -v qemu-system-mips >/dev/null 2>&1; then
    echo "SKIP: qemu-system-mips not found; the virtual hub was not booted"
    exit 0
fi
if [ ! -f "$KERNEL_BIN" ]; then
    echo "FAIL: $KERNEL_BIN missing; run sh tools/hub-vm/build-kernel.sh --kernel $KERNEL_SEL" >&2
    exit 1
fi
if [ -z "$KEY" ]; then
    for k in "$HOME"/.ssh/harmony_owner_ed25519 "$HOME"/.ssh/harmony_owner_rsa; do
        [ -f "$k" ] && KEY=$k && break
    done
fi

RC3_ZIP="${HUB_ZIP_RC3:-}"
if [ -z "$RC3_ZIP" ]; then
    for z in "$REPO_ROOT/../release-2.6.0-rc3/final/melodious-hub-2.6.0-rc3.zip" \
             "$HOME/Repos/harmony/release-2.6.0-rc3/final/melodious-hub-2.6.0-rc3.zip"; do
        [ -f "$z" ] && RC3_ZIP=$z && break
    done
fi

ssh_run() {
    ssh -n -p "$SSH_PORT" -i "$KEY" -o IdentitiesOnly=yes -o BatchMode=yes \
        -o ConnectTimeout=10 -o ServerAliveInterval=5 -o ServerAliveCountMax=3 -o StrictHostKeyChecking=no -o UserKnownHostsFile="$KH" \
        root@127.0.0.1 "$1" 2>/dev/null
}

web_code() {
    curl -s -o /dev/null -w '%{http_code}' --max-time 3 -H 'Accept-Encoding: gzip' "http://127.0.0.1:$WEB_PORT/" 2>/dev/null || echo 000
}

wait_web() { # $1 seconds
    _n=$1
    while [ "$_n" -gt 0 ]; do
        case "$(web_code)" in
            200|301|302|401|403) return 0 ;;
        esac
        sleep 2; _n=$((_n - 2))
    done
    return 1
}

wait_ssh() { # $1 seconds
    _n=$1
    while [ "$_n" -gt 0 ]; do
        ssh_run 'true' >/dev/null 2>&1 && return 0
        sleep 2; _n=$((_n - 2))
    done
    return 1
}

wait_lua() { # $1 seconds
    _n=$1
    while [ "$_n" -gt 0 ]; do
        ssh_run 'ps | grep -q "[/]usr/bin/lua"' >/dev/null 2>&1 && return 0
        sleep 2; _n=$((_n - 2))
    done
    return 1
}

inventory() {
    # Stock-BusyBox-safe commands only (no df/head/grep -E on the hub):
    # free space via the payload busybox-extra df, processes via plain grep.
    ssh_run 'echo ==UNAME==; uname -a; echo ==MTD==; cat /proc/mtd; echo ==DF==; /data/codex/bin/busybox-extra df /data /cache 2>/dev/null; echo ==DROPBEAR==; ls -l /data/codex/bin/dropbear /data/codex/bin/dropbearmulti /data/codex/bin/dropbearkey /usr/sbin/dropbear /data/rootssh/bin/dropbearmulti 2>&1; echo ==PS==; ps | grep lua; ps | grep dropbear; ps | grep codex_webui; ps | grep hal'
}

# RAM calibration lives in run.sh (mem= mapping for --ram 32,
# matching #453/#502 installer-measured usable RAM); there are
# no holder processes to calibrate here. See run.sh and README.

FAILURES=0
check() { # $1 name, rest: pass condition already evaluated by caller via $?
    :
}

# --- stage 1: boot to the web UI -------------------------------------------
HUBVM_WEB_PORT="$WEB_PORT" HUBVM_SSH_PORT="$SSH_PORT" \
    sh "$HERE/run.sh" --stop --name "$NAME" >/dev/null 2>&1 || true
if HUBVM_WEB_PORT="$WEB_PORT" HUBVM_SSH_PORT="$SSH_PORT" \
    sh "$HERE/run.sh" --reset --kernel "$KERNEL_SEL" --mode "$MODE" --ram "$RAM" --name "$NAME" >"$WORK/boot.log" 2>&1 \
    && wait_web 60; then
    stage boot-web PASS "web on 127.0.0.1:$WEB_PORT (kernel=$KERNEL_SEL mode=$MODE ram=${RAM}M)"
else
    stage boot-web FAIL "web UI did not answer; see $WORK/boot.log and $WORK/serial.log"
    tail -n 40 "$WORK/serial.log" 2>/dev/null || true
    FAILURES=1
    [ "$KEEP_RUNNING" -eq 1 ] || HUBVM_WEB_PORT="$WEB_PORT" HUBVM_SSH_PORT="$SSH_PORT" sh "$HERE/run.sh" --stop --name "$NAME" >/dev/null 2>&1 || true
    echo "RESULT FAIL ($FAILURES stage failed)"
    exit 1
fi

# --- stage 2: SSH + inventory ----------------------------------------------
if wait_ssh 90 && wait_lua 30 && inventory >"$WORK/inventory-1.txt" 2>&1 && grep -q 'lua' "$WORK/inventory-1.txt"; then
    stage ssh-inventory PASS "$(grep '^Linux' "$WORK/inventory-1.txt" | cut -c1-80)"
else
    stage ssh-inventory FAIL "ssh or engine process missing; see $WORK/inventory-1.txt"
    FAILURES=1
fi

# --- stage 3: rc3 via install_webui.py from the published zip ---------------
if [ "$SKIP_INSTALL" -eq 1 ]; then
    stage install-webui SKIP "--skip-install"
elif [ -z "$RC3_ZIP" ] || [ ! -f "$RC3_ZIP" ]; then
    stage install-webui SKIP "published rc3 hub zip not found (set HUB_ZIP_RC3)"
else
    ZIPDIR="$WORK/zips/rc3"
    if [ ! -f "$ZIPDIR/install_webui.py" ]; then
        mkdir -p "$ZIPDIR"
        python3 -c "import zipfile,sys; zipfile.ZipFile(sys.argv[1]).extractall(sys.argv[2])" "$RC3_ZIP" "$ZIPDIR" || true
    fi
    INST=$(ls "$ZIPDIR"/*/install_webui.py 2>/dev/null | head -n 1)
    if [ -z "$INST" ]; then
        stage install-webui FAIL "install_webui.py not found inside $RC3_ZIP"
        FAILURES=1
    else
        # phram loses guest RAM (and flash) writes on a QEMU reset, so in
        # phram mode suppress the installer's own reboot; the explicit
        # reboot stage below still tests guest reboot within this run.
        REBOOT_FLAG=""
        [ "$MODE" = phram ] && REBOOT_FLAG="--no-apply-cloud-restart"
        if python3 "$INST" --hub-host 127.0.0.1 --port "$SSH_PORT" --key-path "$KEY" \
            --no-prompt $REBOOT_FLAG >"$WORK/install-webui.log" 2>&1 \
            && wait_web 120 && wait_ssh 120; then
            stage install-webui PASS "rc3 zip installed via install_webui.py; see install-webui.log"
        else
            stage install-webui FAIL "install_webui.py failed; see $WORK/install-webui.log"
            FAILURES=1
        fi
    fi
fi


# --- stage 4: rc3 via the desktop app's Update path --------------------------
if [ "$SKIP_INSTALL" -eq 1 ]; then
    stage desktop-update SKIP "--skip-install"
elif [ -z "$RC3_ZIP" ] || [ ! -f "$RC3_ZIP" ]; then
    stage desktop-update SKIP "published rc3 hub zip not found (set HUB_ZIP_RC3)"
elif ! command -v node >/dev/null 2>&1; then
    stage desktop-update SKIP "node not found"
else
    if node "$HERE/drive-update.js" --zip "$RC3_ZIP" --host 127.0.0.1 \
        --http-port "$WEB_PORT" --ssh-port "$SSH_PORT" --key "$KEY" \
        >"$WORK/desktop-update.log" 2>&1 && wait_web 120 && wait_ssh 120; then
        stage desktop-update PASS "rc3 zip installed via desktop Update path; see desktop-update.log"
    else
        stage desktop-update FAIL "desktop Update path failed; see $WORK/desktop-update.log"
        FAILURES=1
    fi
fi

# --- stage 5: reboot survival ----------------------------------------------
ssh_run 'reboot' >/dev/null 2>&1 || true
_down=0
while [ "$_down" -lt 60 ]; do
    case "$(web_code)" in
        200|301|302|401|403) sleep 1; _down=$((_down + 1)) ;;
        *) break ;;
    esac
done
sleep 3
if wait_web 180 && wait_ssh 180 && wait_lua 60 && inventory >"$WORK/inventory-2.txt" 2>&1 \
    && grep -q 'dropbearmulti' "$WORK/inventory-2.txt" && grep -q 'lua' "$WORK/inventory-2.txt"; then
    stage reboot PASS "web+ssh back after guest reboot; engine and Dropbear present"
else
    stage reboot FAIL "web/ssh did not return after reboot; see $WORK/serial.log"
    FAILURES=1
fi

if [ "$KEEP_RUNNING" -eq 0 ]; then
    HUBVM_WEB_PORT="$WEB_PORT" HUBVM_SSH_PORT="$SSH_PORT" sh "$HERE/run.sh" --stop --name "$NAME" >/dev/null 2>&1 || true
fi

if [ "$FAILURES" -eq 0 ]; then
    echo "RESULT PASS"
    exit 0
fi
echo "RESULT FAIL"
exit 1
