#!/bin/sh
# hub-vm: replay the known escapes against older builds, to prove the VM is
# faithful. Each replay prints REPRODUCED or NOT-REPRODUCED with numbers;
# a miss is a finding about VM fidelity, not a script failure, so the exit
# code is 0 unless a boot itself fails — with one exception: the #575
# flash-log replay is a regression gate (it must FAIL on main and PASS on
# the fix), so the run exits 1 when the current script does not hold the
# breadcrumb cap with bounded memory or the installer does not recover the
# hub. CI has no firmware and skips either way.
#
#   sh tools/hub-vm/replay.sh [--kernel 2631|618] [breadcrumb|flash-log-575|rc2-enospc|rc2-ram32|all]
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
GATE_RC=0
while [ "$#" -gt 0 ]; do
    case $1 in
        --kernel) KERNEL_SEL=$2; shift 2 ;;
        breadcrumb|flash-log-575|rc2-enospc|rc2-ram32|all) WHICH=$1; shift ;;
        *) echo "usage: $0 [--kernel 2631|618] [breadcrumb|flash-log-575|rc2-enospc|rc2-ram32|all]" >&2; exit 2 ;;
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
        -o ConnectTimeout=10 -o ServerAliveInterval=5 -o ServerAliveCountMax=3 -o StrictHostKeyChecking=no \
        -o UserKnownHostsFile="$HERE/work/$1/known_hosts" \
        root@127.0.0.1 "$2" 2>/dev/null
}

web_code() {
    curl -s -o /dev/null -w '%{http_code}' --max-time 3 -H 'Accept-Encoding: gzip' "http://127.0.0.1:$WEB_PORT/" 2>/dev/null || echo 000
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

memfree_kb() { # $1 name
    ssh_run "$1" 'cat /proc/meminfo' 2>/dev/null | awk '/^MemFree:/ {print $2+0}'
}

# (Ballast-holder and oom_adj variants were measured and abandoned:
# holders starve TCG reclaim; see README/replay evidence.)


usable_kb() { # $1 name; installer-measured usable RAM, kB
    ssh_run "$1" 'cat /proc/meminfo' 2>/dev/null \
        | awk '/^MemFree:|^Inactive\(file\):|^SReclaimable:/ {s+=$2} END {print s+0}'
}

settle_ram() { # $1 name; wait until usable RAM is range-stable (engine warm+idle)
    # boot_vm returns at first web answer; the engine keeps loading for
    # ~90 s after that (usable RAM falls from ~14000 to ~4500 kB at
    # --ram 32 as anon pages replace cache), and short-lived tasks can
    # still move it afterwards. Require the sum to stay within a
    # 768 kB band over 60 s before trusting a measurement.
    sleep 90
    _lo=999999999; _hi=0; _w=0; _prev=$(usable_kb "$1")
    while [ "$_w" -lt 18 ]; do
        sleep 10
        _cur=$(usable_kb "$1")
        case "$_cur" in ''|*[!0-9]*) break ;; esac
        [ "$_cur" -lt "$_lo" ] && _lo=$_cur
        [ "$_cur" -gt "$_hi" ] && _hi=$_cur
        _prev=$_cur
        [ $((_hi - _lo)) -le 768 ] && [ "$_w" -ge 5 ] && break
        if [ $((_hi - _lo)) -gt 768 ]; then _lo=$_cur; _hi=$_cur; _w=0; else _w=$((_w + 1)); fi
    done
    echo "settled usable RAM on $1: ${_prev} kB (band $((_hi - _lo)) kB)"
}

run_installer() { # $1 zipdir-with-installer, $2 logfile, rest: extra flags
    _inst=$(ls "$1"/*/install_webui.py 2>/dev/null | head -n 1)
    [ -n "$_inst" ] || return 9
    _log=$2; shift 2
    python3 "$_inst" --hub-host 127.0.0.1 --port "$SSH_PORT" --key-path "$KEY" \
        --no-prompt "$@" >"$_log" 2>&1
}

result() { echo "REPLAY $1 $2 $3"; }

# RAM calibration lives in run.sh (mem= mapping for --ram 32,
# matching #453/#502 installer-measured usable RAM); there are
# no holder processes to calibrate here. See run.sh and README.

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
    WC_RC=$(echo "$WC_OUT" | sed -n 's/^rc=//p' | tail -n 1)
    # REPRODUCED only on the actual failure chain: wc itself fails on the
    # stock hub (no wc applet), the rc1 flush then leaves the oversized
    # file untrimmed, and the rc3 flush (ls -l sizing) trims the same file.
    if [ -n "$WC_RC" ] && [ "$WC_RC" != "0" ] \
        && [ -n "$BEFORE" ] && [ "$BEFORE" -gt 32768 ] && [ "${AFTER_RC1:-0}" -ge "$BEFORE" ] \
        && [ -n "$AFTER_RC3" ] && [ "$AFTER_RC3" -le 32768 ]; then
        result breadcrumb-rc1 REPRODUCED "wc_rc=$WC_RC ($(echo "$WC_OUT" | head -n 1)) size before=$BEFORE after-rc1=$AFTER_RC1 after-rc3=$AFTER_RC3 (cap 32768)"
    else
        result breadcrumb-rc1 NOT-REPRODUCED "wc_rc=${WC_RC:-?} ($(echo "$WC_OUT" | head -n 1)) before=$BEFORE after-rc1=$AFTER_RC1 after-rc3=$AFTER_RC3"
    fi
}

# --- rc2 at #452 fill: ENOSPC mid-install + Dropbear links afterwards -------
# #452 was measured on a real hub whose writes failed with ~106 KiB still
# reported free. The dump's own fill (1268 KiB free) is NOT that condition:
# at dump fill the rc2 sequential install legitimately fits (prune credit
# plus tier-2 growth-only steps), so booting the dump as-is proved
# nothing. Fill /data with incompressible filler to ~106 KiB free first
# (the lowflash.sh loop). The VM's MTD/jffs2 matches the real geometry
# (64 KiB erase blocks, 5120 KiB data — the guest's /proc/mtd, and the
# same jffs2 config as the stock kernel), so at #452's fill rc2 must run
# out of flash mid-install exactly as on the real hub.
replay_rc2_enospc() {
    NAME=replay-rc2
    RC2_ZIP=$(zip_for rc2) || { result rc2-enospc SKIP "rc2 zip not found"; return; }
    extract_zip "$RC2_ZIP" "$HERE/work/zips/rc2" || { result rc2-enospc SKIP "rc2 extract failed"; return; }
    boot_vm "$NAME" 64 || { result rc2-enospc FAIL "boot failed"; stop_vm "$NAME"; return; }
    FREE_DUMP=$(ssh_run "$NAME" '/data/codex/bin/busybox-extra df /data 2>/dev/null | awk "NR==2{print \$4}"')
    ssh_run "$NAME" 'BB=/data/codex/bin/busybox-extra; i=0; while :; do a=$($BB df /data | awk "NR==2 {print \$4}"); [ "$a" -le 106 ] && break; i=$((i + 1)); [ $i -gt 30 ] && break; n=$(( (a - 106) * 9 / 10 )); [ $n -lt 1 ] && n=1; $BB dd if=/dev/urandom of=/data/filler.$i bs=1024 count=$n 2>/dev/null; done' >/dev/null 2>&1
    FREE_BEFORE=$(ssh_run "$NAME" '/data/codex/bin/busybox-extra df /data 2>/dev/null | awk "NR==2{print \$4}"')
    LINKS_BEFORE=$(ssh_run "$NAME" 'ls -l /data/codex/bin/dropbear /data/codex/bin/dropbearkey /usr/sbin/dropbear 2>&1' | tr '\n' ';')
    run_installer "$HERE/work/zips/rc2" "$HERE/work/$NAME/install-rc2.log" >/dev/null
    INST_RC=$?
    LINKS_AFTER=$(ssh_run "$NAME" 'ls -l /data/codex/bin/dropbear /data/codex/bin/dropbearkey /usr/sbin/dropbear 2>&1; ls -l /data/codex/bin/dropbearmulti 2>&1' | tr '\n' ';')
    SSH_AFTER=$(ssh_run "$NAME" 'echo ssh-ok' 2>&1)
    FREE_AFTER=$(ssh_run "$NAME" '/data/codex/bin/busybox-extra df /data 2>/dev/null | awk "NR==2{print \$4}"')
    ENOSPC=$(grep -c 'No space left' "$HERE/work/$NAME/install-rc2.log" 2>/dev/null || echo 0)
    VERDICT=$(grep -o '^verdict=[^ ]*' "$HERE/work/$NAME/install-rc2.log" 2>/dev/null | tail -n 1 | cut -d= -f2)
    stop_vm "$NAME"
    # REPRODUCED only on the #452 failure itself: the installer started
    # (preflight ALLOWED, as on the real hub), hit ENOSPC writing a new
    # copy, and exited non-zero. An ENOSPC line inside an otherwise
    # successful install, or a clean preflight refusal, is not it.
    if [ "$ENOSPC" -gt 0 ] && [ "$INST_RC" -ne 0 ] && [ "$VERDICT" = "ALLOWED" ]; then
        result rc2-enospc REPRODUCED "installer rc=$INST_RC verdict=$VERDICT enospc-lines=$ENOSPC free/data(1K) dump=$FREE_DUMP filled=$FREE_BEFORE after=$FREE_AFTER ssh-after=[$SSH_AFTER] links-after=[$LINKS_AFTER]"
    else
        result rc2-enospc NOT-REPRODUCED "installer rc=$INST_RC verdict=${VERDICT:-?} enospc-lines=$ENOSPC free/data(1K) dump=$FREE_DUMP filled=$FREE_BEFORE after=$FREE_AFTER ssh-after=[$SSH_AFTER] links-before=[$LINKS_BEFORE] links-after=[$LINKS_AFTER]"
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
    SETTLE_LOG=$(settle_ram "$NAME" 2>&1)
    MEMINFO=$(ssh_run "$NAME" 'cat /proc/meminfo' 2>/dev/null | grep -E 'MemTotal|MemFree|Inactive\(file\)|SReclaimable' | tr '\n' ' ' | sed 's/  */ /g')
    MEMFREE=$(ssh_run "$NAME" 'cat /proc/meminfo' 2>/dev/null | awk '/^MemFree:/ {print $2}')
    PRELOG="$HERE/work/$NAME/preflight-rc2.log"
    _inst=$(ls "$HERE"/work/zips/rc2/*/install_webui.py | head -n 1)
    python3 "$_inst" --hub-host 127.0.0.1 --port "$SSH_PORT" --key-path "$KEY" \
        --no-prompt --preflight-only >"$PRELOG" 2>&1 || true
    PRE=$(grep -E 'ram_free_bytes|ram_required_bytes|flash_free_bytes|flash_required_bytes|verdict|BLOCKED' "$PRELOG" | tr '\n' ' ')
    VERDICT=$(grep -o '^verdict=[^ ]*' "$PRELOG" 2>/dev/null | tail -n 1 | cut -d= -f2)
    stop_vm "$NAME"
    # REPRODUCED only when rc2's terminal verdict is a refusal, as on the
    # real 32 MB hubs (#453 BLOCKED_ROLLBACK_CAPACITY). ram_required_bytes
    # is printed on every preflight, ALLOWED or not, so it must never be
    # the trigger.
    case "$VERDICT" in
        BLOCKED*) result rc2-ram32 REPRODUCED "verdict=$VERDICT $SETTLE_LOG guestMemFreeK=${MEMFREE:-?} meminfo[$MEMINFO] preflight: $PRE" ;;
        *) result rc2-ram32 NOT-REPRODUCED "verdict=${VERDICT:-?} $SETTLE_LOG guestMemFreeK=${MEMFREE:-?} meminfo[$MEMINFO] preflight: $PRE" ;;
    esac

    # rc3 full install at 32 MB (fresh boot, same calibrated RAM).
    NAME=replay-rc3-32
    boot_vm "$NAME" 32 || { result rc3-ram32 FAIL "boot failed"; stop_vm "$NAME"; return; }
    SETTLE_LOG3=$(settle_ram "$NAME" 2>&1)
    run_installer "$HERE/work/zips/rc3" "$HERE/work/$NAME/install-rc3.log" >/dev/null
    INST_RC=$?
    PLACE=$(grep -o '^stage_placement=[^ ]*' "$HERE/work/$NAME/install-rc3.log" 2>/dev/null | tail -n 1)
    stop_vm "$NAME"
    echo "rc3-ram32: ${PLACE:-no-placement-line}"
    if [ "$INST_RC" -eq 0 ]; then
        result rc3-ram32 PASS "rc3 install rc=0 at 32M; see install-rc3.log"
    else
        result rc3-ram32 FAIL "rc3 install rc=$INST_RC at 32M; see install-rc3.log"
    fi
}

# --- #575: a log on flash must never fill the hub; a filled hub recovers ---
# The reporter's state: an rc1 install whose breadcrumb (no working trim) grew
# until /data was 98% full and the hub rebooted every 2-3 minutes. The gate
# runs the CURRENT repo's breadcrumb script and installer against that state,
# so it FAILS on main (the flush loads the whole log into awk, the trim fails
# open on the full partition, the installer never frees the log) and PASSES
# with the #575 fix (bounded trim, fail-closed appends, the installer's first
# hub command recovers the flash).
replay_flash_log_575() {
    NAME=replay-575
    boot_vm "$NAME" 64 || { result flash-log-575-flush FAIL "boot failed"; stop_vm "$NAME"; GATE_RC=1; return; }

    # The engine starts well after the web UI; the flush gate's
    # engine-alive check is only meaningful once it runs.
    _w=0
    while [ "$_w" -lt 120 ]; do
      [ "$(ssh_run "$NAME" 'ps | grep -c "[l]ua main.lua"')" = "1" ] && break
      sleep 2; _w=$((_w + 2))
    done

    # 12,271,616 realistic rc1-breadcrumb bytes (the figure from the report;
    # jffs2 compression is what lets such a log exist at all). The upload
    # stops at the partition's real ENOSPC point, which is the physical bound
    # the replay records.
    GEN="$HERE/work/last-boot-12m.log"
    mkdir -p "$HERE/work"
    [ -f "$GEN" ] || python3 - "$GEN" <<'PYEOF' || { result flash-log-575-flush SKIP "could not generate the log"; stop_vm "$NAME"; return; }
import random, sys
random.seed(575)
target = 12271616
out, total, i = [], 0, 0
boot = "=== 2026-12-0%d 0%d:1%d:0%d boot melodious=2.6.0-rc1 kernel=2.6.31-g89d565c ==="
poll = "Dec %2d %02d:%02d:%02d.%03d pimentoblue user.notice luaworks[343]: cs.c.engine [39809]: processMessage(res): [ transport: websocket ] [ id: codex-%d-%06d-%03d ] [ cmd: connect.statedigest?get ] [ errorCode: 304 ] [ errorString: OK ]"
err  = "Dec %2d %02d:%02d:%02d.%03d pimentoblue user.notice luaworks[343]: cs.c.engine [39809]: processMessage(res): [ transport: websocket ] [ id: codex-%d-%06d-%03d ] [ cmd: harmony.command?send ] [ errorCode: 500 ] [ errorString: Internal ]"
lines = []
while total < target:
    r = random.random()
    if r < 0.80:
        ln = poll % (random.randint(1,28), random.randint(0,23), random.randint(0,59), random.randint(0,59), random.randint(0,999), 1765000000+i, random.randint(0,999999), random.randint(0,999))
    elif r < 0.97:
        ln = err % (random.randint(1,28), random.randint(0,23), random.randint(0,59), random.randint(0,59), random.randint(0,999), 1765000000+i, random.randint(0,999999), random.randint(0,999))
    else:
        i += 1
        ln = boot % (random.randint(1,9), random.randint(0,9), random.randint(0,9), random.randint(0,9))
    lines.append(ln)
    total += len(ln) + 1
body = "\n".join(lines) + "\n"
with open(sys.argv[1], "w") as f:
    f.write(body[:target-1] + "\n")
PYEOF

    ssh -p "$SSH_PORT" -i "$KEY" -o IdentitiesOnly=yes -o BatchMode=yes \
        -o StrictHostKeyChecking=no -o UserKnownHostsFile="$HERE/work/$NAME/known_hosts" \
        root@127.0.0.1 'cat > /data/codex/last-boot.log' <"$GEN" >/dev/null 2>&1 || true
    BEFORE=$(ssh_run "$NAME" 'ls -l /data/codex/last-boot.log | awk "{print \$5}"')
    FREE_BEFORE=$(ssh_run "$NAME" '/data/codex/bin/busybox-extra df /data 2>/dev/null | awk "NR==2{print \$4}"')

    # The current repo's script, run with a peak-memory sampler: duration,
    # peak awk VmHWM kB, and what is left of the file and the partition.
    ssh -p "$SSH_PORT" -i "$KEY" -o IdentitiesOnly=yes -o BatchMode=yes \
        -o StrictHostKeyChecking=no -o UserKnownHostsFile="$HERE/work/$NAME/known_hosts" \
        root@127.0.0.1 'cat > /var/volatile/codex_breadcrumb_main.sh && chmod 755 /var/volatile/codex_breadcrumb_main.sh' \
        <"$REPO_ROOT/payload/scripts/codex_breadcrumb.sh" >/dev/null 2>&1
    ssh -p "$SSH_PORT" -i "$KEY" -o IdentitiesOnly=yes -o BatchMode=yes \
        -o StrictHostKeyChecking=no -o UserKnownHostsFile="$HERE/work/$NAME/known_hosts" \
        root@127.0.0.1 'cat > /var/volatile/gate575.sh && chmod 755 /var/volatile/gate575.sh' <<'GATEEOF' >/dev/null 2>&1
#!/bin/sh
# Run the real flush once, timed, and watch the peak VmHWM of the awk
# processes the flush itself spawns (its own process tree: children of the
# script, and their children). A /proc-wide sampler would catch the hub's
# background awks — the engine's, netmonitor's, the egress guard's — instead
# of the one under test.
T0=$(sed -n "s/^\([0-9]*\)\..*$/\1/p" /proc/uptime)
/var/volatile/codex_breadcrumb_main.sh flush >/dev/null 2>&1 &
FP=$!
PEAK=0
while kill -0 $FP 2>/dev/null; do
  v=$(awk -v fp=$FP 'FNR == NR { if ($1 == "Pid:") cp = $2; if ($1 == "PPid:" && $2 == fp) mids[cp] = 1; next }
      /^Name:/ { n = $2 } /^PPid:/ { pp = $2 } /^VmHWM:/ { if (n == "awk" && (pp == fp || pp in mids) && $2+0 > p) p = $2+0 }
      END { print p + 0 }' /proc/[0-9]*/status /proc/[0-9]*/status 2>/dev/null)
  case "$v" in ""|*[!0-9]*) ;; *) [ "$v" -gt "$PEAK" ] && PEAK=$v ;; esac
done
wait $FP
FLUSH_RC=$?
T1=$(sed -n "s/^\([0-9]*\)\..*$/\1/p" /proc/uptime)
echo "FLUSH rc=$FLUSH_RC seconds=$((T1-T0))"
echo "TRIM_PEAK_KB=$PEAK"
GATEEOF
    GATE=$(ssh_run "$NAME" 'sh /var/volatile/gate575.sh')
    MEAS=$(echo "$GATE" | sed -n 's/^FLUSH //p')
    AFTER=$(ssh_run "$NAME" 'ls -l /data/codex/last-boot.log | awk "{print \$5}"')
    FREE_AFTER=$(ssh_run "$NAME" '/data/codex/bin/busybox-extra df /data 2>/dev/null | awk "NR==2{print \$4}"')
    ENGINE=$(ssh_run "$NAME" 'ps | grep -c "[l]ua main.lua"')

    PEAK_KB=$(echo "$GATE" | sed -n 's/^TRIM_PEAK_KB=\([0-9]*\).*/\1/p')
    SECS=$(echo "$MEAS" | sed -n 's/.*seconds=\([0-9]*\).*/\1/p')
    FLUSH_OK=1
    [ -n "$AFTER" ] && [ "$AFTER" -le 32768 ] || FLUSH_OK=0
    [ -n "$FREE_AFTER" ] && [ "$FREE_AFTER" -ge 1000 ] || FLUSH_OK=0
    [ -n "$PEAK_KB" ] && [ "$PEAK_KB" -gt 0 ] && [ "$PEAK_KB" -le 4096 ] || FLUSH_OK=0
    [ "$ENGINE" = "1" ] || FLUSH_OK=0
    if [ "$FLUSH_OK" = 1 ]; then
        result flash-log-575-flush PASS "log ${BEFORE}B -> ${AFTER}B, flush ${SECS}s, trim awk peak ${PEAK_KB} kB (the file is never held in memory), /data free ${FREE_BEFORE} -> ${FREE_AFTER} KiB, engine alive"
    else
        result flash-log-575-flush FAIL "log ${BEFORE}B -> ${AFTER}B, flush ${SECS:-?}s, trim awk peak ${PEAK_KB:-?} kB, /data free ${FREE_BEFORE} -> ${FREE_AFTER:-?} KiB, engine=${ENGINE:-?} (want: <=32768B, <=4096 kB trim peak, >=1000 KiB free, engine alive)"
        GATE_RC=1
    fi

    # The update leg: the repo's installer against the same hub, with the
    # oversized log back (the flush gate just trimmed it). Its first hub
    # command must recover the log before flash is measured.
    ssh -p "$SSH_PORT" -i "$KEY" -o IdentitiesOnly=yes -o BatchMode=yes \
        -o StrictHostKeyChecking=no -o UserKnownHostsFile="$HERE/work/$NAME/known_hosts" \
        root@127.0.0.1 'cat > /data/codex/last-boot.log' <"$GEN" >/dev/null 2>&1 || true
    LOG_REFILLED=$(ssh_run "$NAME" 'ls -l /data/codex/last-boot.log | awk "{print \$5}"')
    PRELOG="$HERE/work/$NAME/preflight.log"
    python3 "$REPO_ROOT/install_webui.py" --hub-host 127.0.0.1 --port "$SSH_PORT" \
        --key-path "$KEY" --no-prompt --preflight-only >"$PRELOG" 2>&1 || true
    FREED=$(grep -o 'freed [0-9]* KB from an oversized log' "$PRELOG" | tail -n 1)
    LOG_AFTER=$(ssh_run "$NAME" 'ls -l /data/codex/last-boot.log | awk "{print \$5}"')
    VERDICT=$(grep -o '^verdict=[^ ]*' "$PRELOG" 2>/dev/null | tail -n 1 | cut -d= -f2)
    FLASH_FREE=$(grep -o '^flash_free_bytes=[0-9]*' "$PRELOG" | tail -n 1)
    stop_vm "$NAME"
    UPDATE_OK=1
    [ -n "$LOG_REFILLED" ] && [ "$LOG_REFILLED" -gt 262144 ] || UPDATE_OK=0
    [ -n "$FREED" ] || UPDATE_OK=0
    [ -n "$LOG_AFTER" ] && [ "$LOG_AFTER" -le 32768 ] || UPDATE_OK=0
    if [ "$UPDATE_OK" = 1 ]; then
        result flash-log-575-update PASS "refilled to ${LOG_REFILLED}B; installer said '$FREED' as its first hub command; log now ${LOG_AFTER}B; ${FLASH_FREE}; verdict=${VERDICT:-?}"
    else
        result flash-log-575-update FAIL "refilled=${LOG_REFILLED:-?}B, installer freed='$FREED', log=${LOG_AFTER:-?}B, ${FLASH_FREE:-no-flash-line}, verdict=${VERDICT:-?} (want: a 'freed N KB from an oversized log' line and a log <=32768B)"
        GATE_RC=1
    fi
}

case "$WHICH" in
    breadcrumb) replay_breadcrumb ;;
    flash-log-575) replay_flash_log_575 ;;
    rc2-enospc) replay_rc2_enospc ;;
    rc2-ram32) replay_rc2_ram32 ;;
    all) replay_breadcrumb; replay_flash_log_575; replay_rc2_enospc; replay_rc2_ram32 ;;
    *) echo "usage: $0 [breadcrumb|flash-log-575|rc2-enospc|rc2-ram32|all]" >&2; exit 2 ;;
esac
exit "$GATE_RC"
