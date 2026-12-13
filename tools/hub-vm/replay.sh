#!/bin/sh
# hub-vm: replay the known escapes against older builds, to prove the VM is
# faithful. Each replay prints REPRODUCED or NOT-REPRODUCED with numbers;
# a miss is a finding about VM fidelity, not a script failure, so the exit
# code is 0 unless a boot itself fails.
#
#   sh tools/hub-vm/replay.sh [--kernel 2631|618] [breadcrumb|rc2-enospc|rc2-ram32|all]
#
# Env: HUBVM_KERNEL (2631|618, default 2631), HUBVM_MODE (phram|ide),
# HUBVM_WEB_PORT (8080), HUBVM_SSH_PORT (12222),
# HUBVM_KEY, HUB_ZIP_RC1/RC2/RC3 (searched in ../release-2.6.0-rc*/final/).
# SKIP (exit 0) without the flash dump or QEMU, like check.sh.
set -u

HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
REPO_ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)
MODE="${HUBVM_MODE:-phram}"
KERNEL_SEL="${HUBVM_KERNEL:-2631}"
WEB_PORT="${HUBVM_WEB_PORT:-8080}"
SSH_PORT="${HUBVM_SSH_PORT:-12222}"
KEY="${HUBVM_KEY:-}"
WHICH="all"
while [ "$#" -gt 0 ]; do
    case $1 in
        --kernel) KERNEL_SEL=$2; shift 2 ;;
        breadcrumb|rc2-enospc|rc2-ram32|all) WHICH=$1; shift ;;
        *) echo "usage: $0 [--kernel 2631|618] [breadcrumb|rc2-enospc|rc2-ram32|all]" >&2; exit 2 ;;
    esac
done
case "$KERNEL_SEL" in
    2631) KERNEL_BIN="$HERE/out/vmlinux-hubvm-2631" ;;
    618) KERNEL_BIN="$HERE/out/vmlinux-hubvm" ;;
    *) echo "FAIL: --kernel must be 2631 or 618" >&2; exit 2 ;;
esac

zip_for() { # $1 rc tag; env override HUB_ZIP_RC1/RC2/RC3, else release dirs
    _env=""
    case "$1" in
        rc1) _env="${HUB_ZIP_RC1:-}" ;;
        rc2) _env="${HUB_ZIP_RC2:-}" ;;
        rc3) _env="${HUB_ZIP_RC3:-}" ;;
    esac
    for z in "$_env" \
             "$REPO_ROOT/../release-2.6.0-$1/final/melodious-hub-2.6.0-$1.zip" \
             "$HOME/Repos/harmony/release-2.6.0-$1/final/melodious-hub-2.6.0-$1.zip"; do
        [ -n "$z" ] && [ -f "$z" ] && { echo "$z"; return 0; }
    done
    return 1
}

extract_zip() { # $1 zip, $2 destdir
    mkdir -p "$2"
    [ -f "$2/.extracted" ] && return 0
    python3 -c "import zipfile,sys; zipfile.ZipFile(sys.argv[1]).extractall(sys.argv[2])" "$1" "$2" || return 1
    touch "$2/.extracted"
}

# --- preflight --------------------------------------------------------------
FLASH_DIR=""
for candidate in "${HUB1_FLASH_DIR:-}" "$REPO_ROOT/../hub1-flash-backup-2026-12-07" \
                 "$HOME/Repos/harmony/hub1-flash-backup-2026-12-07"; do
    [ -n "$candidate" ] || continue
    if [ -f "$candidate/mtd4.bin" ]; then FLASH_DIR=$candidate; break; fi
done
if [ -z "$FLASH_DIR" ]; then
    echo "SKIP: Hub 1 flash dump not present; replays did not run"
    exit 0
fi
if ! command -v qemu-system-mips >/dev/null 2>&1; then
    echo "SKIP: qemu-system-mips not found; replays did not run"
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

ssh_run() { # $1 name (for known_hosts), $2 command
    ssh -n -p "$SSH_PORT" -i "$KEY" -o IdentitiesOnly=yes -o BatchMode=yes \
        -o ConnectTimeout=10 -o StrictHostKeyChecking=no \
        -o UserKnownHostsFile="$HERE/work/$1/known_hosts" \
        root@127.0.0.1 "$2" 2>/dev/null
}

web_code() {
    curl -s -o /dev/null -w '%{http_code}' --max-time 3 "http://127.0.0.1:$WEB_PORT/" 2>/dev/null || echo 000
}

boot_vm() { # $1 name, $2 ram
    HUBVM_WEB_PORT="$WEB_PORT" HUBVM_SSH_PORT="$SSH_PORT" \
        sh "$HERE/run.sh" --stop --name "$1" >/dev/null 2>&1 || true
    HUBVM_WEB_PORT="$WEB_PORT" HUBVM_SSH_PORT="$SSH_PORT" \
        sh "$HERE/run.sh" --reset --kernel "$KERNEL_SEL" --mode "$MODE" --ram "$2" --name "$1" \
        >"$HERE/work/$1/boot.log" 2>&1 || return 1
    _n=180
    while [ "$_n" -gt 0 ]; do
        case "$(web_code)" in 200|301|302|401|403) return 0 ;; esac
        sleep 2; _n=$((_n - 2))
    done
    # SSH may be up even if the web UI is slow; the stages decide.
    _n=120
    while [ "$_n" -gt 0 ]; do
        ssh_run "$1" 'true' >/dev/null 2>&1 && return 0
        sleep 2; _n=$((_n - 2))
    done
    return 1
}

stop_vm() {
    HUBVM_WEB_PORT="$WEB_PORT" HUBVM_SSH_PORT="$SSH_PORT" \
        sh "$HERE/run.sh" --stop --name "$1" >/dev/null 2>&1 || true
}

run_installer() { # $1 zipdir-with-installer, $2 logfile, rest: extra flags
    _inst=$(ls "$1"/*/install_webui.py 2>/dev/null | head -n 1)
    [ -n "$_inst" ] || return 9
    _log=$2; shift 2
    python3 "$_inst" --hub-host 127.0.0.1 --port "$SSH_PORT" --key-path "$KEY" \
        --no-prompt "$@" >"$_log" 2>&1
}

result() { echo "REPLAY $1 $2 $3"; }

# --- rc1 breadcrumb: wc trim failure -----------------------------------------
replay_breadcrumb() {
    NAME=replay-rc1
    RC1_ZIP=$(zip_for rc1) || { result breadcrumb-rc1 SKIP "rc1 zip not found"; return; }
    RC3_ZIP=$(zip_for rc3) || { result breadcrumb-rc1 SKIP "rc3 zip not found"; return; }
    extract_zip "$RC1_ZIP" "$HERE/work/zips/rc1" || { result breadcrumb-rc1 SKIP "rc1 extract failed"; return; }
    extract_zip "$RC3_ZIP" "$HERE/work/zips/rc3" || { result breadcrumb-rc1 SKIP "rc3 extract failed"; return; }
    boot_vm "$NAME" 64 || { result breadcrumb-rc1 FAIL "boot failed"; stop_vm "$NAME"; return; }

    WC_OUT=$(ssh_run "$NAME" 'wc -c /etc/version; echo rc=$?' 2>&1)
    # Grow the flash breadcrumb past its 32 KiB cap, then run the rc1 script.
    BEFORE=$(ssh_run "$NAME" 'i=0; : > /data/codex/last-boot.log; while [ $i -lt 1400 ]; do echo "2026-01-01 codex replay padding line error"; i=$((i+1)); done >> /data/codex/last-boot.log; ls -l /data/codex/last-boot.log | awk "{print \$5}"')
    RC1_SCRIPT=$(ls "$HERE"/work/zips/rc1/*/payload/scripts/codex_breadcrumb.sh | head -n 1)
    ssh_run "$NAME" 'cat > /var/volatile/codex_breadcrumb.sh; chmod 755 /var/volatile/codex_breadcrumb.sh' \
        <"$RC1_SCRIPT" >/dev/null 2>&1 || true
    # ssh_run passes the command with -n (stdin closed); upload properly:
    ssh -p "$SSH_PORT" -i "$KEY" -o IdentitiesOnly=yes -o BatchMode=yes \
        -o StrictHostKeyChecking=no -o UserKnownHostsFile="$HERE/work/$NAME/known_hosts" \
        root@127.0.0.1 'cat > /var/volatile/codex_breadcrumb.sh && chmod 755 /var/volatile/codex_breadcrumb.sh' \
        <"$RC1_SCRIPT" >/dev/null 2>&1 || true
    ssh_run "$NAME" '/var/volatile/codex_breadcrumb.sh flush; ls -l /data/codex/last-boot.log | awk "{print \$5}"' >/dev/null 2>&1 || true
    AFTER_RC1=$(ssh_run "$NAME" 'ls -l /data/codex/last-boot.log | awk "{print \$5}"')
    # Control: the rc3 script (ls -l sizing) must trim the same file.
    RC3_SCRIPT=$(ls "$HERE"/work/zips/rc3/*/payload/scripts/codex_breadcrumb.sh | head -n 1)
    ssh -p "$SSH_PORT" -i "$KEY" -o IdentitiesOnly=yes -o BatchMode=yes \
        -o StrictHostKeyChecking=no -o UserKnownHostsFile="$HERE/work/$NAME/known_hosts" \
        root@127.0.0.1 'cat > /var/volatile/codex_breadcrumb.sh && chmod 755 /var/volatile/codex_breadcrumb.sh' \
        <"$RC3_SCRIPT" >/dev/null 2>&1 || true
    ssh_run "$NAME" '/var/volatile/codex_breadcrumb.sh flush' >/dev/null 2>&1 || true
    AFTER_RC3=$(ssh_run "$NAME" 'ls -l /data/codex/last-boot.log | awk "{print \$5}"')
    stop_vm "$NAME"
    if [ -n "$BEFORE" ] && [ "$BEFORE" -gt 32768 ] && [ "${AFTER_RC1:-0}" -ge "$BEFORE" ] \
        && [ -n "$AFTER_RC3" ] && [ "$AFTER_RC3" -le 32768 ]; then
        result breadcrumb-rc1 REPRODUCED "wc=$(echo "$WC_OUT" | head -n 1) size before=$BEFORE after-rc1=$AFTER_RC1 after-rc3=$AFTER_RC3 (cap 32768)"
    else
        result breadcrumb-rc1 NOT-REPRODUCED "wc=$(echo "$WC_OUT" | head -n 1) before=$BEFORE after-rc1=$AFTER_RC1 after-rc3=$AFTER_RC3"
    fi
}

# --- rc2 at Hub 1 fill: #452 ENOSPC + Dropbear links afterwards --------------
replay_rc2_enospc() {
    NAME=replay-rc2
    RC2_ZIP=$(zip_for rc2) || { result rc2-enospc SKIP "rc2 zip not found"; return; }
    extract_zip "$RC2_ZIP" "$HERE/work/zips/rc2" || { result rc2-enospc SKIP "rc2 extract failed"; return; }
    boot_vm "$NAME" 64 || { result rc2-enospc FAIL "boot failed"; stop_vm "$NAME"; return; }
    FREE_BEFORE=$(ssh_run "$NAME" '/data/codex/bin/busybox-extra df /data 2>/dev/null | awk "NR==2{print \$4}"')
    LINKS_BEFORE=$(ssh_run "$NAME" 'ls -l /data/codex/bin/dropbear /data/codex/bin/dropbearkey /usr/sbin/dropbear 2>&1' | tr '\n' ';')
    run_installer "$HERE/work/zips/rc2" "$HERE/work/$NAME/install-rc2.log" >/dev/null
    INST_RC=$?
    LINKS_AFTER=$(ssh_run "$NAME" 'ls -l /data/codex/bin/dropbear /data/codex/bin/dropbearkey /usr/sbin/dropbear 2>&1; ls -l /data/codex/bin/dropbearmulti 2>&1' | tr '\n' ';')
    SSH_AFTER=$(ssh_run "$NAME" 'echo ssh-ok' 2>&1)
    FREE_AFTER=$(ssh_run "$NAME" '/data/codex/bin/busybox-extra df /data 2>/dev/null | awk "NR==2{print \$4}"')
    ENOSPC=$(grep -c 'No space left' "$HERE/work/$NAME/install-rc2.log" 2>/dev/null || echo 0)
    stop_vm "$NAME"
    if [ "$ENOSPC" -gt 0 ]; then
        result rc2-enospc REPRODUCED "installer rc=$INST_RC enospc-lines=$ENOSPC free/data(1K) before=$FREE_BEFORE after=$FREE_AFTER ssh-after=[$SSH_AFTER] links-after=[$LINKS_AFTER]"
    else
        result rc2-enospc NOT-REPRODUCED "installer rc=$INST_RC enospc-lines=$ENOSPC free/data(1K) before=$FREE_BEFORE after=$FREE_AFTER ssh-after=[$SSH_AFTER] links-before=[$LINKS_BEFORE] links-after=[$LINKS_AFTER]"
    fi
}

# --- rc2 at -m 32: #453 RAM preflight; rc3 at -m 32 should pass ---------------
replay_rc2_ram32() {
    NAME=replay-rc2-32
    RC2_ZIP=$(zip_for rc2) || { result rc2-ram32 SKIP "rc2 zip not found"; return; }
    RC3_ZIP=$(zip_for rc3) || { result rc3-ram32 SKIP "rc3 zip not found"; return; }
    extract_zip "$RC2_ZIP" "$HERE/work/zips/rc2" || { result rc2-ram32 SKIP "rc2 extract failed"; }
    extract_zip "$RC3_ZIP" "$HERE/work/zips/rc3" || { result rc3-ram32 SKIP "rc3 extract failed"; }
    boot_vm "$NAME" 32 || { result rc2-ram32 FAIL "boot failed"; stop_vm "$NAME"; return; }
    MEMFREE=$(ssh_run "$NAME" 'grep MemFree /proc/meminfo' | awk '{print $2}')
    PRELOG="$HERE/work/$NAME/preflight-rc2.log"
    _inst=$(ls "$HERE"/work/zips/rc2/*/install_webui.py | head -n 1)
    python3 "$_inst" --hub-host 127.0.0.1 --port "$SSH_PORT" --key-path "$KEY" \
        --no-prompt --preflight-only >"$PRELOG" 2>&1 || true
    PRE=$(grep -E 'ram_free_bytes|ram_required_bytes|flash_free_bytes|flash_required_bytes|verdict|BLOCKED' "$PRELOG" | tr '\n' ' ')
    stop_vm "$NAME"
    case "$PRE" in
        *BLOCKED*|*ram_required*) result rc2-ram32 REPRODUCED "guestMemFreeK=$MEMFREE preflight: $PRE" ;;
        *) result rc2-ram32 NOT-REPRODUCED "guestMemFreeK=$MEMFREE preflight: $PRE" ;;
    esac

    # rc3 full install at 32 MB (fresh boot at the same RAM).
    NAME=replay-rc3-32
    boot_vm "$NAME" 32 || { result rc3-ram32 FAIL "boot failed"; stop_vm "$NAME"; return; }
    run_installer "$HERE/work/zips/rc3" "$HERE/work/$NAME/install-rc3.log" >/dev/null
    INST_RC=$?
    stop_vm "$NAME"
    if [ "$INST_RC" -eq 0 ]; then
        result rc3-ram32 PASS "rc3 install rc=0 at 32M; see install-rc3.log"
    else
        result rc3-ram32 FAIL "rc3 install rc=$INST_RC at 32M; see install-rc3.log"
    fi
}

case "$WHICH" in
    breadcrumb) replay_breadcrumb ;;
    rc2-enospc) replay_rc2_enospc ;;
    rc2-ram32) replay_rc2_ram32 ;;
    all) replay_breadcrumb; replay_rc2_enospc; replay_rc2_ram32 ;;
    *) echo "usage: $0 [breadcrumb|rc2-enospc|rc2-ram32|all]" >&2; exit 2 ;;
esac
exit 0
