#!/bin/sh
# hub-vm: install onto a nearly full /data and check what the hub ends up as.
#
#   sh tools/hub-vm/lowflash.sh --free-kb 184 [--kernel 2631|618] [--via python|desktop]
#       [--installer-dir DIR] [--zip HUB_ZIP] [--ram 64|32] [--skip-flash-check]
#       [--name NAME] [--keep-running]
#
# Boots a fresh copy of Hub 1's flash (the dump's own backup generations and
# fill, so the installer's cleanup has something to remove, as on a real
# hub), fills /data with incompressible filler until the hub reports
# --free-kb free, runs the installer, and then judges the hub:
#
#   COMPLETED    the installer succeeded and every payload file is the new one
#   REFUSED      the installer refused before writing (exit 2) and every
#                payload file still has its OLD md5
#   ROLLED-BACK  the install started, ran out of flash, and every payload file
#                went back to its OLD md5
#
# Any of the three passes ONLY with: no .codex-new/.codex-rb left behind, SSH
# up, the web UI answering, and the Dropbear links intact. A hub with some old
# and some new files (the rc4 hub-VM gate's 184 KB result: five restores
# failed, the web UI gone) is a FAIL.
#
# --via python   install_webui.py from --installer-dir (default: this repo)
# --via desktop  the desktop app's Update path (drive-update.js) with --zip
#                (a published or locally built melodious-hub zip)
# --skip-flash-check   python only: pass --skip-flash-check, so the install
#                starts even when the preflight would refuse it. This is how a
#                rollback that runs out of flash is exercised on purpose.
#
# Env: HUBVM_SSH_PORT (12222), HUBVM_WEB_PORT (8080: install_webui.py probes
# the hub's port 8080 on the host it is given), HUBVM_KEY.
# SKIP (exit 0) without the flash dump, QEMU or the built kernel, like
# check.sh. Needs python3 (and node for --via desktop).
set -u

HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
REPO_ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)
FREE_KB=""
KERNEL_SEL="${HUBVM_KERNEL:-2631}"
VIA=python
INSTALLER_DIR=$REPO_ROOT
ZIP=""
RAM=64
SKIP_FLASH_CHECK=0
NAME=lowflash
KEEP_RUNNING=0
SSH_PORT="${HUBVM_SSH_PORT:-12222}"
WEB_PORT="${HUBVM_WEB_PORT:-8080}"
KEY="${HUBVM_KEY:-}"
while [ "$#" -gt 0 ]; do
    case $1 in
        --free-kb) FREE_KB=$2; shift 2 ;;
        --kernel) KERNEL_SEL=$2; shift 2 ;;
        --via) VIA=$2; shift 2 ;;
        --installer-dir) INSTALLER_DIR=$2; shift 2 ;;
        --zip) ZIP=$2; shift 2 ;;
        --ram) RAM=$2; shift 2 ;;
        --skip-flash-check) SKIP_FLASH_CHECK=1; shift ;;
        --name) NAME=$2; shift 2 ;;
        --keep-running) KEEP_RUNNING=1; shift ;;
        *) echo "usage: $0 --free-kb N [--kernel 2631|618] [--via python|desktop] [--installer-dir DIR] [--zip ZIP] [--ram 64|32] [--skip-flash-check] [--name NAME] [--keep-running]" >&2; exit 2 ;;
    esac
done
[ -n "$FREE_KB" ] || { echo "FAIL: --free-kb is required" >&2; exit 2; }
case "$KERNEL_SEL" in
    2631) KERNEL_BIN="$HERE/out/vmlinux-hubvm-2631" ;;
    618) KERNEL_BIN="$HERE/out/vmlinux-hubvm" ;;
    *) echo "FAIL: --kernel must be 2631 or 618" >&2; exit 2 ;;
esac

WORK="$HERE/work/$NAME"
KH="$WORK/known_hosts"
mkdir -p "$WORK"

FLASH_DIR=""
for candidate in "${HUB1_FLASH_DIR:-}" "$REPO_ROOT/../hub1-flash-backup-2026-12-07" \
                 "$HOME/Repos/harmony/hub1-flash-backup-2026-12-07"; do
    [ -n "$candidate" ] || continue
    if [ -f "$candidate/mtd4.bin" ]; then FLASH_DIR=$candidate; break; fi
done
[ -n "$FLASH_DIR" ] || { echo "SKIP: Hub 1 flash dump not present; the virtual hub was not booted"; exit 0; }
command -v qemu-system-mips >/dev/null 2>&1 || { echo "SKIP: qemu-system-mips not found; the virtual hub was not booted"; exit 0; }
[ -f "$KERNEL_BIN" ] || { echo "FAIL: $KERNEL_BIN missing; run sh tools/hub-vm/build-kernel.sh --kernel $KERNEL_SEL" >&2; exit 1; }
if [ -z "$KEY" ]; then
    for k in "$HOME"/.ssh/harmony_owner_ed25519 "$HOME"/.ssh/harmony_owner_rsa; do
        [ -f "$k" ] && KEY=$k && break
    done
fi

ssh_run() {
    ssh -n -p "$SSH_PORT" -i "$KEY" -o IdentitiesOnly=yes -o BatchMode=yes \
        -o ConnectTimeout=10 -o ServerAliveInterval=5 -o ServerAliveCountMax=3 -o StrictHostKeyChecking=no -o UserKnownHostsFile="$KH" \
        root@127.0.0.1 "$1" 2>&1
}
web_code() { curl -s -o /dev/null -w '%{http_code}' --max-time 3 -H 'Accept-Encoding: gzip' "http://127.0.0.1:$WEB_PORT/" 2>/dev/null || echo 000; }
wait_for() { # $1 seconds, rest: command
    _n=$1; shift
    while [ "$_n" -gt 0 ]; do
        "$@" >/dev/null 2>&1 && return 0
        sleep 2; _n=$((_n - 2))
    done
    return 1
}
web_up() { case "$(web_code)" in 200|301|302|401|403) return 0 ;; esac; return 1; }
ssh_up() { ssh_run true; }
stop_vm() { HUBVM_WEB_PORT="$WEB_PORT" HUBVM_SSH_PORT="$SSH_PORT" sh "$HERE/run.sh" --stop --name "$NAME" >/dev/null 2>&1 || true; }

# The files the installers replace, with the md5 the new payload gives each:
# "<dest> <md5>" lines from the installer under test (python), configuration
# files (kept, never replaced) left out.
payload_md5s() {
    python3 -I - "$INSTALLER_DIR" <<'PY'
import hashlib, importlib.util, sys
from pathlib import Path
root = Path(sys.argv[1])
sys.path.insert(0, str(root))
spec = importlib.util.spec_from_file_location("install_webui_under_test", root / "install_webui.py")
mod = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mod)
inst = mod.Installer.__new__(mod.Installer)
inst.args = mod.parse_args(["--hub-host", "127.0.0.1"])
inst.hub_id = "1234"
inst.build_inventory()
for cand in inst.candidates:
    if cand.kind in ("binary", "runtime", "plugin") and cand.dest != "/data/codex/bin/dropbearmulti":
        print(cand.dest, hashlib.md5(cand.data()).hexdigest())
PY
}
hub_md5s() { # stdin: "<dest> <md5>" lines -> "<dest> <md5|absent>" from the hub
    _list=$(awk '{print $1}')
    ssh_run "for p in $(echo $_list); do if [ -f \"\$p\" ]; then set -- \$(md5sum \"\$p\"); echo \"\$p \$1\"; else echo \"\$p absent\"; fi; done"
}

stage() { echo "STAGE $1 $2 $3"; }

# RAM calibration lives in run.sh (mem= mapping for --ram 32,
# matching #453/#502 installer-measured usable RAM); there are
# no holder processes to calibrate here. See run.sh and README.

stop_vm
if ! HUBVM_WEB_PORT="$WEB_PORT" HUBVM_SSH_PORT="$SSH_PORT" sh "$HERE/run.sh" --reset --kernel "$KERNEL_SEL" --mode ide --ram "$RAM" --name "$NAME" >"$WORK/boot.log" 2>&1 \
    || ! wait_for 120 web_up || ! wait_for 120 ssh_up; then
    stage boot FAIL "the hub did not come up; see $WORK/boot.log and $WORK/serial.log"
    stop_vm
    echo "RESULT FAIL"
    exit 1
fi

payload_md5s > "$WORK/new.md5" || { stage payload FAIL "could not read the payload from $INSTALLER_DIR"; stop_vm; echo "RESULT FAIL"; exit 1; }
# OLD: what the hub has now, for exactly the files the payload replaces.
hub_md5s < "$WORK/new.md5" > "$WORK/old.md5"

# Fill /data with incompressible filler until the hub reports --free-kb free.
BB=/data/codex/bin/busybox-extra
# jffs2 charges node headers and erase-block slack on top of the bytes
# written, so approach the target in steps of 90% of the remaining gap
# instead of writing the gap at once and overshooting.
ssh_run "i=0; while :; do a=\$($BB df /data | awk 'NR==2 {print \$4}'); [ \"\$a\" -le $FREE_KB ] && break; i=\$((i + 1)); [ \$i -gt 30 ] && break; n=\$(( (a - $FREE_KB) * 9 / 10 )); [ \$n -lt 1 ] && n=1; $BB dd if=/dev/urandom of=/data/filler.\$i bs=1024 count=\$n 2>/dev/null; done; $BB df /data | awk 'NR==2 {print \"free_kb=\" \$4}'" > "$WORK/fill.log"
GOT_KB=$(sed -n 's/^free_kb=//p' "$WORK/fill.log" | tail -n 1)
echo "free flash before the install: ${GOT_KB:-?} KB (asked for $FREE_KB)"

# --- the install --------------------------------------------------------------
RC=0
case $VIA in
    python)
        FLAGS="--no-prompt --no-apply-cloud-restart"
        [ "$SKIP_FLASH_CHECK" -eq 1 ] && FLAGS="$FLAGS --skip-flash-check"
        # shellcheck disable=SC2086
        python3 "$INSTALLER_DIR/install_webui.py" --hub-host 127.0.0.1 --port "$SSH_PORT" --key-path "$KEY" $FLAGS \
            >"$WORK/install.log" 2>&1 || RC=$?
        ;;
    desktop)
        [ -n "$ZIP" ] && [ -f "$ZIP" ] || { stage desktop FAIL "--zip <melodious-hub zip> is required for --via desktop"; stop_vm; echo "RESULT FAIL"; exit 1; }
        node "$HERE/drive-update.js" --zip "$ZIP" --host 127.0.0.1 --http-port "$WEB_PORT" --ssh-port "$SSH_PORT" --key "$KEY" \
            >"$WORK/install.log" 2>&1 || RC=$?
        ;;
    *) echo "FAIL: --via must be python or desktop" >&2; stop_vm; exit 2 ;;
esac
echo "installer exit code: $RC (log: $WORK/install.log)"

# --- judge the hub ---------------------------------------------------------------
wait_for 90 web_up; WEB_OK=$?
wait_for 60 ssh_up; SSH_OK=$?
hub_md5s < "$WORK/new.md5" > "$WORK/after.md5" 2>/dev/null
NEW_N=0; OLD_N=0; MIXED_N=0
while read -r dest nmd5; do
    omd5=$(awk -v d="$dest" '$1 == d {print $2}' "$WORK/old.md5")
    amd5=$(awk -v d="$dest" '$1 == d {print $2}' "$WORK/after.md5")
    if [ "$amd5" = "$omd5" ] && [ "$amd5" != "$nmd5" ]; then OLD_N=$((OLD_N + 1))
    elif [ "$amd5" = "$nmd5" ] && [ "$amd5" != "$omd5" ]; then NEW_N=$((NEW_N + 1))
    elif [ "$amd5" = "$nmd5" ]; then :   # unchanged by this update: either state
    else MIXED_N=$((MIXED_N + 1)); echo "  neither old nor new: $dest ($amd5)"
    fi
done < "$WORK/new.md5"
LEFT=$(ssh_run 'ls /data/codex/bin/*.codex-* /data/codex/*.codex-* /pkg/*/*.codex-* /usr/sbin/*.codex-* /opt/luaworks/tasks/connectserver/*.codex-* /etc/init.d/*.codex-* 2>/dev/null')
LINKS=$(ssh_run 'ls -l /data/codex/bin/dropbear /data/codex/bin/dropbearkey 2>/dev/null' | grep -c -- '-> dropbearmulti')
FREE_AFTER=$(ssh_run "$BB df /data | awk 'NR==2 {print \$4}'")

VERDICT=FAIL; WHAT=""
if [ "$MIXED_N" -gt 0 ]; then WHAT="$MIXED_N payload file(s) are neither old nor new"
elif [ "$NEW_N" -gt 0 ] && [ "$OLD_N" -gt 0 ]; then WHAT="MIXED VERSIONS: $NEW_N new file(s) and $OLD_N old file(s)"
elif [ "$NEW_N" -gt 0 ]; then
    [ "$RC" -eq 0 ] && VERDICT=COMPLETED || WHAT="new files on the hub but the installer exited $RC"
elif [ "$RC" -eq 2 ]; then VERDICT=REFUSED
elif [ "$RC" -eq 0 ]; then WHAT="the installer reported success with no new file on the hub"
else VERDICT=ROLLED-BACK
fi
if [ "$VERDICT" != FAIL ]; then
    [ "$WEB_OK" -eq 0 ] || { VERDICT=FAIL; WHAT="the web UI is not answering"; }
    [ "$SSH_OK" -eq 0 ] || { VERDICT=FAIL; WHAT="SSH is not answering"; }
    [ -z "$LEFT" ] || { VERDICT=FAIL; WHAT="temp files left behind: $LEFT"; }
    [ "$LINKS" -eq 2 ] || { VERDICT=FAIL; WHAT="the Dropbear links are not intact"; }
fi
echo "after: new=$NEW_N old=$OLD_N web=$([ "$WEB_OK" -eq 0 ] && echo up || echo DOWN) ssh=$([ "$SSH_OK" -eq 0 ] && echo up || echo DOWN) links=$LINKS free=${FREE_AFTER:-?}KB"

if [ "$VERDICT" = FAIL ]; then
    stage "lowflash-${FREE_KB}kb-${VIA}" FAIL "$WHAT (see $WORK/install.log)"
else
    stage "lowflash-${FREE_KB}kb-${VIA}" PASS "$VERDICT at ${GOT_KB:-$FREE_KB} KB free; web up, SSH up, no temp files, Dropbear links intact"
fi
[ "$KEEP_RUNNING" -eq 1 ] || stop_vm
if [ "$VERDICT" = FAIL ]; then echo "RESULT FAIL"; exit 1; fi
echo "RESULT PASS ($VERDICT)"
