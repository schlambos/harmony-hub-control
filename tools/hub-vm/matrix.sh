#!/bin/sh
# hub-vm: one cell of the install/update capacity matrix (Sprint 2).
#
#   sh tools/hub-vm/matrix.sh --state STATE[,STATE...] --via python|ps1|desktop
#       [--mode update|install|reinstall] [--tree DIR] [--kernel 2631|618]
#       [--base-flash FILE] [--from LABEL] [--name NAME] [--ssh-port N] [--web-port N]
#
# Boots a fresh copy of Hub 1's flash (originals never written), puts the
# virtual hub into the named resource states, runs one installer from --tree
# (default: this repository) against it, and judges the hub:
#
#   INSTALLED   every payload file is the new one, and after a reboot the web
#               UI, SSH, the engine and both Dropbear links are up
#   REFUSED     the installer stopped before changing anything (every payload
#               file still has its old md5, no temp files) with a plain message
#   ROLLED-BACK it changed files, failed, and put them back (not allowed: a
#               refusal must come before any change)
#   MIXED       some files new, some old, or neither
#   BROKEN      web UI, SSH or the Dropbear links are down afterwards
#
# Only INSTALLED and REFUSED pass. Prints one line:
#   CELL state=<states> via=<via> mode=<mode> outcome=<OUTCOME> <detail>
#
# States (combine with commas):
#   ram32        a 32 MB hub (--ram 32, alias for ram32-tight, mem=23M)
#   ram32-tight  a 32 MB hub (--ram 32-tight, mem=23M)
#   ram32-real   a 32 MB hub (--ram 32-real, mem=33M)
#   hog          long uptime (#114): RAM held in tmpfs until usable RAM is
#                about 6 MB on a 64 MB hub, 2.5 MB on a 32 MB one
#   data-roomy   /data with the old backup generations removed (about 2.5 MB free)
#   data1300     the dump as it is (Hub 1: about 1.3 MB free)
#   data500 data280 data184 data106   /data filled to that many KB free
#   cache-empty  /cache with the stock crash logs removed
#   cache-near   /cache filled to about 300 KB free
#   cache-ota    a Logitech firmware download staged (/cache/tempOta)
#   cache-fr     /cache/factoryreset present
#   db-foreign   /data/codex/bin/dropbearmulti is not one of our builds
#   db-none      /data/codex/bin/dropbearmulti is missing
#   half         a half-finished earlier update: .codex-new/.codex-rb files,
#                a RAM stage and a /cache stage left behind
#   extender     a Harmony Hub Extender package in /pkg/moosehead (400 KB)
#   ng           Harmony-NG leftovers (/usr/sbin/dropbearkey a link, /data/stock_backup)
#
# Modes: update (default), install (the hub has no /data/codex/hub_id: a
# first install; python and ps1 only), reinstall (python/ps1 --clean-install,
# desktop "Reinstall All Files").
#
# SKIP (exit 0) without the flash dump, QEMU or the kernel, like check.sh.
set -u

HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
REPO_ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)
STATES=base
VIA=python
MODE=update
TREE=$REPO_ROOT
KERNEL_SEL="${HUBVM_KERNEL:-2631}"
NAME=matrix
SSH_PORT="${HUBVM_SSH_PORT:-12222}"
WEB_PORT="${HUBVM_WEB_PORT:-8080}"
KEY="${HUBVM_KEY:-}"
HUB_ID=15390924
PWSH="${PWSH:-pwsh}"
BASE_FLASH=""
FROM_LABEL="2.5.0"
while [ "$#" -gt 0 ]; do
    case $1 in
        --state) STATES=$2; shift 2 ;;
        --via) VIA=$2; shift 2 ;;
        --mode) MODE=$2; shift 2 ;;
        --tree) TREE=$(CDPATH= cd -- "$2" && pwd); shift 2 ;;
        --kernel) KERNEL_SEL=$2; shift 2 ;;
        --base-flash) BASE_FLASH=$2; shift 2 ;;
        --from) FROM_LABEL=$2; shift 2 ;;
        --name) NAME=$2; shift 2 ;;
        --ssh-port) SSH_PORT=$2; shift 2 ;;
        --web-port) WEB_PORT=$2; shift 2 ;;
        *) echo "usage: see the header of $0" >&2; exit 2 ;;
    esac
done
case "$KERNEL_SEL" in
    2631) KERNEL_BIN="$HERE/out/vmlinux-hubvm-2631" ;;
    618) KERNEL_BIN="$HERE/out/vmlinux-hubvm" ;;
    *) echo "FAIL: --kernel must be 2631 or 618" >&2; exit 2 ;;
esac
case "$VIA" in python|ps1|desktop) ;; *) echo "FAIL: --via must be python, ps1 or desktop" >&2; exit 2 ;; esac
case "$MODE" in update|install|reinstall) ;; *) echo "FAIL: --mode must be update, install or reinstall" >&2; exit 2 ;; esac
# install_webui.py and .ps1 check the web UI on port 8080 of the host they
# are given, so their forward must land there.
if [ "$VIA" != desktop ] && [ "$WEB_PORT" != 8080 ]; then
    echo "FAIL: --via $VIA needs --web-port 8080 (the installers probe the hub's port 8080)" >&2; exit 2
fi

has_state() { case ",$STATES," in *",$1,"*) return 0 ;; esac; return 1; }
RAM=64
has_state ram32 && RAM=32
has_state ram32-tight && RAM=32-tight
has_state ram32-real && RAM=32-real

WORK="$HERE/work/$NAME"
KH="$WORK/known_hosts"
mkdir -p "$WORK"
rm -f "$KH"
LOG="$WORK/cell.log"
: > "$LOG"
note() { echo "$*" >> "$LOG"; }

FLASH_DIR=""
for candidate in "${HUB1_FLASH_DIR:-}" "$REPO_ROOT/../hub1-flash-backup-2026-12-07" \
                 "$HOME/Repos/harmony/hub1-flash-backup-2026-12-07"; do
    [ -n "$candidate" ] || continue
    if [ -f "$candidate/mtd4.bin" ]; then FLASH_DIR=$candidate; break; fi
done
[ -n "$FLASH_DIR" ] || { echo "SKIP: Hub 1 flash dump not present; the virtual hub was not booted"; exit 0; }
command -v qemu-system-mips >/dev/null 2>&1 || { echo "SKIP: qemu-system-mips not found"; exit 0; }
[ -f "$KERNEL_BIN" ] || { echo "SKIP: $KERNEL_BIN missing (sh tools/hub-vm/build-kernel.sh --kernel $KERNEL_SEL)"; exit 0; }
if [ -z "$KEY" ]; then
    for k in "$HOME"/.ssh/harmony_owner_ed25519 "$HOME"/.ssh/harmony_owner_rsa; do
        [ -f "$k" ] && KEY=$k && break
    done
fi
PINNED_DROPBEAR="$TREE/payload/bin/dropbearmulti"
[ -f "$PINNED_DROPBEAR" ] || PINNED_DROPBEAR="$REPO_ROOT/payload/bin/dropbearmulti"

ssh_run() {
    ssh -n -p "$SSH_PORT" -i "$KEY" -o IdentitiesOnly=yes -o BatchMode=yes -o ConnectTimeout=10 \
        -o ServerAliveInterval=5 -o ServerAliveCountMax=3 -o StrictHostKeyChecking=no \
        -o UserKnownHostsFile="$KH" root@127.0.0.1 "$1" 2>>"$LOG"
}
ssh_put() { # $1 remote path; stdin: bytes
    ssh -p "$SSH_PORT" -i "$KEY" -o IdentitiesOnly=yes -o BatchMode=yes -o ConnectTimeout=10 \
        -o StrictHostKeyChecking=no -o UserKnownHostsFile="$KH" root@127.0.0.1 "cat > $1" 2>>"$LOG"
}
web_up() {
    case "$(curl -s -o /dev/null -w '%{http_code}' --max-time 3 -H 'Accept-Encoding: gzip' "http://127.0.0.1:$WEB_PORT/" 2>/dev/null)" in
        200|301|302|401|403) return 0 ;;
    esac
    return 1
}
wait_for() { # $1 seconds, rest: command
    _n=$1; shift
    while [ "$_n" -gt 0 ]; do
        "$@" >/dev/null 2>&1 && return 0
        sleep 2; _n=$((_n - 2))
    done
    return 1
}
ssh_up() { ssh_run true; }
engine_up() { ssh_run 'ps | grep -q "[/]usr/bin/lua"'; }
stop_vm() { HUBVM_WEB_PORT="$WEB_PORT" HUBVM_SSH_PORT="$SSH_PORT" sh "$HERE/run.sh" --stop --name "$NAME" >/dev/null 2>&1 || true; }
cell() { echo "CELL state=$STATES via=$VIA mode=$MODE outcome=$1 $2"; note "CELL outcome=$1 $2"; }
usable_kb() { ssh_run 'cat /proc/meminfo' | awk '/^MemFree:|^Inactive\(file\):|^SReclaimable:/ {s += $2} END {print s + 0}'; }
BB=/data/codex/bin/busybox-extra
df_kb() { ssh_run "$BB df $1 | awk 'NR==2 {print \$4}'"; }
fill_to() { # $1 mount, $2 target KB free, $3 file prefix
    ssh_run "i=0; while :; do a=\$($BB df $1 | awk 'NR==2 {print \$4}'); [ \"\$a\" -le $2 ] && break; i=\$((i + 1)); [ \$i -gt 30 ] && break; n=\$(( (a - $2) * 9 / 10 )); [ \$n -lt 1 ] && n=1; $BB dd if=/dev/urandom of=$3.\$i bs=1024 count=\$n 2>/dev/null; done"
}

# --- boot ------------------------------------------------------------------
stop_vm
RESET_FLAG="--reset"
if [ -n "$BASE_FLASH" ]; then
    if [ ! -f "$BASE_FLASH" ]; then
        cell SETUP-FAILED "missing base flash $BASE_FLASH"; exit 2
    fi
    cp "$BASE_FLASH" "$WORK/flash.bin" || { cell SETUP-FAILED "could not copy $BASE_FLASH"; exit 2; }
    RESET_FLAG=""
fi
if ! HUBVM_WEB_PORT="$WEB_PORT" HUBVM_SSH_PORT="$SSH_PORT" sh "$HERE/run.sh" $RESET_FLAG --kernel "$KERNEL_SEL" \
        --mode ide --ram "$RAM" --name "$NAME" >"$WORK/boot.log" 2>&1 \
    || ! wait_for 150 web_up || ! wait_for 120 ssh_up; then
    cell BOOT-FAILED "the virtual hub did not come up; see $WORK/serial.log"
    stop_vm; exit 1
fi
# Let the engine finish loading: usable RAM falls for about 90 s after the
# web UI first answers (tools/hub-vm/README.md, Calibration).
sleep 90

# --- states ------------------------------------------------------------------
for s in $(echo "$STATES" | tr ',' ' '); do
    case $s in
        base|ram32|ram32-tight|ram32-real|data1300) ;;
        data-roomy) ssh_run 'rm -rf /data/codex/resource-backups/* /data/codex-backups/webui-handoff-*' ;;
        data500) fill_to /data 500 /data/filler ;;
        data280) fill_to /data 280 /data/filler ;;
        data184) fill_to /data 184 /data/filler ;;
        data106) fill_to /data 106 /data/filler ;;
        cache-empty) ssh_run 'rm -f /cache/crashlog-*.json' ;;
        cache-near) fill_to /cache 300 /cache/filler ;;
        cache-ota) ssh_run ': > /cache/tempOta' ;;
        cache-fr) ssh_run ': > /cache/factoryreset' ;;
        db-foreign)
            # The pinned build plus one byte: not one of our builds, still runs.
            { cat "$PINNED_DROPBEAR"; printf 'x'; } | ssh_put /data/codex/bin/dropbearmulti.matrix
            ssh_run 'chmod 755 /data/codex/bin/dropbearmulti.matrix && mv -f /data/codex/bin/dropbearmulti.matrix /data/codex/bin/dropbearmulti' ;;
        db-none) ssh_run 'rm -f /data/codex/bin/dropbearmulti' ;;
        half)
            ssh_run 'cp /data/codex/bin/codex_webos /data/codex/bin/codex_webui.codex-new; cp /data/codex/init.sh /data/codex/init.sh.codex-rb;
                cp /usr/sbin/dropbear /usr/sbin/dropbear.codex-new;
                mkdir -p /var/volatile/codex-update-1700000000/files /var/volatile/codex-update-1700000000/rb;
                cp /data/codex/bin/codex_androidtv /var/volatile/codex-update-1700000000/files/x;
                echo "RESULT ok reboot" > /var/volatile/codex-update-1700000000/log;
                mkdir -p /cache/codex-install-0123456789ab; cp /data/codex/bin/codex_webos /cache/codex-install-0123456789ab/rb-00-x' ;;
        extender) ssh_run "mkdir -p /pkg/moosehead && $BB dd if=/dev/urandom of=/pkg/moosehead/blob bs=1024 count=400 2>/dev/null" ;;
        ng) ssh_run 'mkdir -p /data/stock_backup; cp /usr/sbin/dropbearkey /data/stock_backup/dropbearkey.orig 2>/dev/null; rm -f /usr/sbin/dropbearkey; ln -s /data/dropbearmulti /usr/sbin/dropbearkey' ;;
        hog) ;;  # last: it depends on what the other states left in RAM
        *) cell SETUP-FAILED "unknown state $s"; stop_vm; exit 2 ;;
    esac
done
if [ "$MODE" = install ]; then
    ssh_run 'rm -f /data/codex/hub_id'
fi
if has_state hog; then
    target=6000
    case "$RAM" in 32|32-tight|32-real) target=2500 ;; esac
    have=$(usable_kb)
    n=$((have - target))
    [ "$n" -gt 0 ] && ssh_run "$BB dd if=/dev/zero of=/var/volatile/codex-matrix-hog bs=1024 count=$n 2>/dev/null"
fi
MEM_BEFORE=$(usable_kb)
DATA_BEFORE=$(df_kb /data)
CACHE_BEFORE=$(df_kb /cache)
note "before: usable_ram_kb=$MEM_BEFORE data_free_kb=$DATA_BEFORE cache_free_kb=$CACHE_BEFORE"

# --- what the payload installs -------------------------------------------------
python3 -I - "$TREE" > "$WORK/new.md5" <<'PY'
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
    if cand.kind in ("binary", "runtime", "plugin") and cand.dest != mod.DROPBEAR_DEST:
        print(cand.dest, hashlib.md5(cand.data()).hexdigest())
PY
hub_md5s() {
    _list=$(awk '{print $1}' "$WORK/new.md5")
    ssh_run "for p in $(echo $_list); do if [ -f \"\$p\" ]; then set -- \$(md5sum \"\$p\"); echo \"\$p \$1\"; else echo \"\$p absent\"; fi; done"
}
hub_md5s > "$WORK/old.md5"

# --- the installer -------------------------------------------------------------
RC=0
case $VIA in
    python)
        set -- --hub-host 127.0.0.1 --port "$SSH_PORT" --key-path "$KEY" --no-prompt --dropbearmulti "$PINNED_DROPBEAR"
        [ "$MODE" = install ] && set -- "$@" --hub-id "$HUB_ID"
        [ "$MODE" = reinstall ] && set -- "$@" --clean-install --hub-id "$HUB_ID"
        python3 "$TREE/install_webui.py" "$@" >"$WORK/install.log" 2>&1 || RC=$?
        ;;
    ps1)
        set -- -HubHost 127.0.0.1 -Port "$SSH_PORT" -KeyPath "$KEY" -NoPrompt -DropbearMulti "$PINNED_DROPBEAR"
        [ "$MODE" = install ] && set -- "$@" -HubId "$HUB_ID"
        [ "$MODE" = reinstall ] && set -- "$@" -CleanInstall -HubId "$HUB_ID"
        "$PWSH" -NoProfile -File "$TREE/install_webui.ps1" "$@" >"$WORK/install.log" 2>&1 || RC=$?
        ;;
    desktop)
        if [ "$MODE" = install ]; then
            cell N/A "the desktop Update path does not do first installs (the Setup Wizard runs install_webui.py)"
            stop_vm; exit 0
        fi
        VERSION=$(sed -n 's/^  "version": "\(.*\)",$/\1/p' "$TREE/desktop/package.json")
        ZIP="$WORK/melodious-hub-$VERSION.zip"
        python3 - "$TREE" "$VERSION" "$ZIP" <<'PY'
import sys, zipfile
from pathlib import Path
tree, version, out = Path(sys.argv[1]), sys.argv[2], sys.argv[3]
top = f"melodious-hub-{version}/"
with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as z:
    for sub in ("bin", "helpers", "activity", "mqtt", "scripts", "androidtv", "modules"):
        for p in sorted((tree / "payload" / sub).rglob("*")):
            if p.is_file() and p.name != "dropbearmulti":
                z.write(p, top + str(p.relative_to(tree)))
    z.write(tree / "install_webui.py", top + "install_webui.py")
PY
        FORCE=""
        [ "$MODE" = reinstall ] && FORCE="--force"
        HUBVM_DESKTOP="$TREE/desktop" MATRIX_DROPBEAR="$PINNED_DROPBEAR" node "$HERE/drive-update.js" --zip "$ZIP" --host 127.0.0.1 \
            --http-port "$WEB_PORT" --ssh-port "$SSH_PORT" --key "$KEY" $FORCE >"$WORK/install.log" 2>&1 || RC=$?
        ;;
esac
note "installer exit code: $RC"
# The desktop updater's hub-side log (hub_update.sh) is in RAM until the next reboot.
if [ "$VIA" = desktop ]; then
    { echo "=== hub_update.sh logs ==="; ssh_run 'for l in /var/volatile/codex-update-*/log /cache/codex-update-*/log; do [ -f "$l" ] && { echo "--- $l"; cat "$l"; }; done; cat /data/codex/.hub-update-result 2>/dev/null'; } >> "$WORK/install.log" 2>&1
fi

# --- judge -------------------------------------------------------------------
wait_for 240 web_up; WEB_OK=$?
wait_for 120 ssh_up; SSH_OK=$?
hub_md5s > "$WORK/after.md5"
NEW_N=0; OLD_N=0; ODD_N=0
while read -r dest nmd5; do
    omd5=$(awk -v d="$dest" '$1 == d {print $2}' "$WORK/old.md5")
    amd5=$(awk -v d="$dest" '$1 == d {print $2}' "$WORK/after.md5")
    if [ "$amd5" = "$nmd5" ] && [ "$omd5" = "$nmd5" ]; then :
    elif [ "$amd5" = "$nmd5" ]; then NEW_N=$((NEW_N + 1))
    elif [ "$amd5" = "$omd5" ]; then OLD_N=$((OLD_N + 1))
    else ODD_N=$((ODD_N + 1)); note "neither old nor new: $dest ($amd5)"
    fi
done < "$WORK/new.md5"
LEFT=$(ssh_run 'ls /data/codex/bin/*.codex-new /data/codex/bin/*.codex-rb /data/codex/*.codex-new /data/codex/*.codex-rb /pkg/*/*.codex-new /pkg/*/*.codex-rb /usr/sbin/*.codex-new /etc/init.d/*.codex-new /opt/luaworks/tasks/connectserver/*.codex-new 2>/dev/null' | tr '\n' ' ')
STAGES=$(ssh_run 'ls -d /var/volatile/codex-install-* /var/volatile/codex-update-*/files /cache/codex-install-* /cache/codex-update-* 2>/dev/null' | tr '\n' ' ')
MSG=$(grep -E -m1 "Nothing (was )?changed|nothing (was )?changed|No persistent changes|Nothing was written|Terminal verdict: BLOCKED|This hub can't|RESULT nothing-changed|RESULT refused" "$WORK/install.log" | cut -c1-200)
INSTALLED_LINES=$(grep -c -E '^  installed dest=|^STEP writing|"replaced":' "$WORK/install.log" 2>/dev/null || true)
ROLLED=$(grep -c -E 'rolled back|rollback verified|RESULT rolled-back|Rolling back|went back to its previous software' "$WORK/install.log" 2>/dev/null || true)

OUTCOME=""; WHY=""
if [ "$ODD_N" -gt 0 ] || { [ "$NEW_N" -gt 0 ] && [ "$OLD_N" -gt 0 ]; }; then
    OUTCOME=MIXED; WHY="new=$NEW_N old=$OLD_N neither=$ODD_N"
elif [ "$NEW_N" -gt 0 ] || { [ "$OLD_N" -eq 0 ] && [ "$RC" -eq 0 ]; }; then
    if [ "$RC" -ne 0 ]; then OUTCOME=MIXED; WHY="new files but the installer exited $RC"
    else OUTCOME=INSTALLED; fi
elif [ "${ROLLED:-0}" -gt 0 ]; then
    OUTCOME=ROLLED-BACK; WHY="changed files, failed, put them back"
elif [ "$RC" -ne 0 ] && [ -n "$MSG" ]; then
    OUTCOME=REFUSED; WHY="$MSG"
elif [ "$RC" -ne 0 ]; then
    OUTCOME=FAILED; WHY="exit $RC with no plain refusal: $(grep -E -m1 'ERROR|FATAL|Error' "$WORK/install.log" | cut -c1-160)"
else
    OUTCOME=FAILED; WHY="exit 0 but no new file on the hub"
fi
if [ "$OUTCOME" = INSTALLED ] || [ "$OUTCOME" = REFUSED ]; then
    [ "$WEB_OK" -eq 0 ] || { OUTCOME=BROKEN; WHY="web UI down"; }
    [ "$SSH_OK" -eq 0 ] || { OUTCOME=BROKEN; WHY="SSH down"; }
    [ -z "$LEFT" ] || { OUTCOME=BROKEN; WHY="temp files left: $LEFT"; }
fi
if [ "$OUTCOME" = INSTALLED ]; then
    [ -z "$STAGES" ] || { OUTCOME=BROKEN; WHY="staging left behind: $STAGES"; }
fi
# A successful install must also survive a reboot.
if [ "$OUTCOME" = INSTALLED ] || [ "$OUTCOME" = REFUSED ]; then
    ssh_run 'rm -f /cache/factoryreset; (sleep 1; reboot) >/dev/null 2>&1 &' >/dev/null 2>&1 || true
    sleep 20
    if wait_for 240 web_up && wait_for 120 ssh_up && wait_for 120 engine_up; then
        LINKS=$(ssh_run 'ls -l /data/codex/bin/dropbear /data/codex/bin/dropbearkey 2>/dev/null' | grep -c -- '-> dropbearmulti')
        DBOK=$(ssh_run '[ -s /data/codex/bin/dropbearmulti ] && echo ok')
        if [ "$OUTCOME" = INSTALLED ] && { [ "${LINKS:-0}" -ne 2 ] || [ "$DBOK" != ok ]; }; then
            OUTCOME=BROKEN; WHY="after the reboot the Dropbear links or binary are missing (links=$LINKS)"
        fi
        hub_md5s > "$WORK/reboot.md5"
        if [ "$OUTCOME" = INSTALLED ] && ! cmp -s "$WORK/after.md5" "$WORK/reboot.md5"; then
            OUTCOME=BROKEN; WHY="files changed across the reboot"
        fi
    else
        OUTCOME=BROKEN; WHY="the hub did not come back after a reboot (web, SSH or the engine)"
    fi
fi
DATA_AFTER=$(df_kb /data)
cell "$OUTCOME" "rc=$RC ram=${MEM_BEFORE}kB data=${DATA_BEFORE}->${DATA_AFTER:-?}KB cache=${CACHE_BEFORE}KB from=$FROM_LABEL ram_profile=$RAM ${WHY}"
stop_vm
case "$OUTCOME" in INSTALLED|REFUSED|N/A) exit 0 ;; esac
exit 1
