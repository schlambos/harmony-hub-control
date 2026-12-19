#!/bin/sh
# Melodious hub update, run ON THE HUB by the macOS app over SSH.
# The app has already downloaded the hub release from GitHub, checked it
# against the release's SHA256SUMS.txt, and copied the changed files into a
# private RAM staging folder with a plan. This script is the installer's
# transaction (install_webui.py), done on the hub so it finishes even if the
# phone drops off Wi-Fi:
#   verify every staged file -> check RAM -> rollback copies in RAM ->
#   bounded handoff backup in RAM -> reserve the wiring temp files ->
#   replace files one at a time (<dest>.codex-new, verify, rename;
#   codex_webui last) -> save the handoff backup to flash if space
#   allows -> wiring (rename the reserved temps into place) -> restart
#   services and health-check :8080 (roll back on failure), or reboot
#   when boot scripts or plugins changed. Every exit path prints a
#   RESULT line, including a shell exit trapped at the wiring step.
# Low-flash hubs (#411): one file at a time keeps the peak at the largest
# single file, not every new copy at once. If a write runs out of flash,
# older backup generations are pruned to the newest one of each kind and
# the write retried; a file whose new copy alone still does not fit is
# freed first (its verified RAM rollback copy already exists), then
# written and renamed in. Any failure rolls every touched file back.
# Free flash is measured, not assumed (#452): when the app stages the
# installer's flash probe (<stage>/codex_flash_free) and its per-file
# estimates (<stage>/flash, "<name> <bytes on flash>" lines), apply refuses
# before anything is written if the update cannot fit even with each old
# copy freed first, saying how much is missing, and measures again before
# every file: a new copy the measured flash cannot hold beside the old one
# is not attempted there, its old copy is freed first. Without the probe
# (an older app) it behaves as before.
#
#   sh hub_update.sh status <dest>...  one "file <md5|absent> <dest>" line each,
#                                      then "memfree_kb N", "hub_id yes|no", and
#                                      "melodious off" if /etc/melodious-off is set;
#                                      first removes stale codex-update-* stages
#                                      no running update owns (see below)
#   sh hub_update.sh apply <stage>     <stage>/plan lines:
#                                      "<md5> <mode> <reboot 0|1> <name> <dest>",
#                                      files in <stage>/files/<name>; progress and
#                                      the final "RESULT ..." line go to <stage>/log.
#                                      A reboot wipes that RAM log before the app
#                                      can read it, so the ok-reboot result is also
#                                      written to /data/codex/.hub-update-result with
#                                      this stage's name before the reboot.
#
# BusyBox 1.13 on the hub: only cat cp mv rm chmod mkdir ln ls md5sum grep sed
# awk cut date dirname sleep ps killall reboot (no stat, mktemp, df, head, tail,
# wc, sort or printf).

set -u
R=${HUB_UPDATE_ROOT:-}
HANDOFF_ROOT=$R/data/codex-backups
HANDOFF_BUDGET=262144
HANDOFF_KEEP=3
# Backup generations kept by cleanup_legacy; lowered to 1 by
# prune_backups_to_one when an install runs out of flash (#411).
CLEANUP_KEEP=3
# :8080 in /proc/net/tcp; tests may point the health check elsewhere.
HEALTH_PORT_HEX=${HEALTH_PORT_HEX:-1F90}
HEALTH_WAIT=${HEALTH_WAIT:-60}
HANDOFF_PATHS="/etc/init.d/rcS.local /opt/luaworks/tasks/connectserver/netservicestarter.lua /usr/sbin/dropbear /usr/sbin/dropbearkey /data/codex/hub_id /data/codex/cloud_blocker.conf /data/codex/offline_egress_guard.sh /data/codexmqtt/config.json /pkg/codexactivity/codexactivity.lua /pkg/codexactivity/manifest.json"

# Flash kept spare on top of an estimate, as install_webui.py (#452): the
# hub reports free space jffs2 will not give to a write. On a real hub no
# write succeeded with 106,496 bytes still reported free, so keep 128 KiB
# plus 10% of the estimate.
FLASH_MARGIN_BYTES=131072
FLASH_MARGIN_PERCENT=10

md5_of() { md5sum "$1" 2>/dev/null | cut -d' ' -f1; }
# Free flash on /data in bytes from the staged probe; empty when there is
# no probe or it gives no usable answer.
flash_avail() {
  [ -x "$1/codex_flash_free" ] || return 0
  "$1/codex_flash_free" "${HUB_FLASH_PATH:-/data}" 2>/dev/null |
    sed -n 's/^flash type=[^ ]* total_bytes=[0-9]* free_bytes=[0-9]* avail_bytes=\([0-9][0-9]*\) path=.*$/\1/p'
}
# The same, read again while it is under $2 and still rising: space freed
# by the step before is reported only once its erase blocks are erased.
flash_avail_settled() {
  fa=$(flash_avail "$1")
  fn=0
  while [ -n "$fa" ] && [ "$fa" -lt "$2" ] && [ "$fn" -lt 3 ]; do
    sleep "${HUB_FLASH_SETTLE:-2}"
    fb=$(flash_avail "$1")
    fn=$((fn + 1))
    if [ -z "$fb" ] || [ "$fb" -le "$fa" ]; then break; fi
    fa=$fb
  done
  echo "$fa"
}
# Estimated flash bytes of staged file $2 (from <stage>/flash); empty when unknown.
flash_est() { [ -f "$1/flash" ] && awk -v n="$2" '$1 == n && $2 ~ /^[0-9]+$/ { print $2; exit }' "$1/flash"; }
flash_margin() { echo $((FLASH_MARGIN_BYTES + $1 * FLASH_MARGIN_PERCENT / 100)); }

# Automatic dead-legacy cleanup, the installer's classes (install_webui.py):
# harmony-hub-root staging folders, its spare Dropbear (only while SSH runs
# the installed one and the copy has no other name), Melodious backup
# generations past the newest 3 per kind, incomplete handoff folders, and
# .codex-new/.codex-rb temp files next to plan destinations. Never touches
# /data/resources, /pkg/moosehead, stock firmware, or anything else.
cleanup_legacy() {
  S=$1
  say() { echo "$*" >> "$S/log"; }
  for d in "$R"/data/codexssh_*_stage; do
    [ -d "$d" ] || continue
    rm -rf "$d" && say "STEP cleanup removed $d"
  done
  if [ -f "$R/data/rootssh/bin/dropbearmulti" ] && [ ! -L "$R/data/rootssh/bin/dropbearmulti" ] &&
     [ -x "$R/data/codex/bin/dropbear" ] &&
     grep /data/codex/bin/dropbear "$R/usr/sbin/dropbear" >/dev/null 2>&1; then
    set -- $(ls -il "$R/data/rootssh/bin/dropbearmulti" 2>/dev/null)
    if [ "${3:-}" = "1" ]; then
      rm -f "$R/data/rootssh/bin/dropbearmulti" "$R/data/rootssh/bin/dropbear" "$R/data/rootssh/bin/dropbearkey" &&
        say "STEP cleanup removed $R/data/rootssh/bin/dropbearmulti"
    fi
  fi
  for pat in '[0-9][0-9][0-9][0-9][0-9][0-9][0-9][0-9]_[0-9][0-9][0-9][0-9][0-9][0-9]' 'settings_[0-9]*'; do
    old=$(ls -d "$R/data/codex/resource-backups"/$pat 2>/dev/null | awk -v keep="$CLEANUP_KEEP" '{ a[NR] = $0 } END {
      for (i = 2; i <= NR; i++) { v = a[i]; j = i - 1; while (j > 0 && a[j] > v) { a[j + 1] = a[j]; j-- } a[j + 1] = v }
      for (i = 1; i <= NR - keep; i++) print a[i] }')
    for d in $old; do rm -rf "$d" && say "STEP cleanup removed $d"; done
  done
  for d in "$HANDOFF_ROOT"/.incomplete-webui-handoff-*; do
    [ -d "$d" ] || continue
    rm -rf "$d" && say "STEP cleanup removed $d"
  done
  if [ -f "$S/plan" ]; then
    # fd 3 + t_* names: apply's install loop reads the plan on stdin and
    # keeps its place in md5/mode/reboot/name/dest across a prune call
    # from inside that loop; a plain nested read loop would consume the
    # rest of the plan and clear those variables at EOF.
    while read t_md5 t_mode t_reboot t_name t_dest <&3; do
      rm -f "$R$t_dest.codex-new" "$R$t_dest.codex-rb"
    done 3< "$S/plan"
  fi
}
# Low-flash (#411): keep only the newest backup generation of each kind,
# for when an install write runs out of flash. Re-runs the legacy cleanup
# with keep=1 (resource/settings generations, incomplete handoffs, temps)
# and prunes installer handoff generations the same way. The newest
# generation of each kind always stays.
prune_backups_to_one() {
  S=$1
  CLEANUP_KEEP=1
  cleanup_legacy "$S"
  CLEANUP_KEEP=3
  held=$(ls -d "$HANDOFF_ROOT"/webui-handoff-* 2>/dev/null | grep '/webui-handoff-[0-9]\{8\}-[0-9]\{6\}$' |
    awk -v keep=1 '{ a[NR] = $0 } END {
      for (i = 2; i <= NR; i++) { v = a[i]; j = i - 1; while (j > 0 && a[j] > v) { a[j + 1] = a[j]; j-- } a[j + 1] = v }
      for (i = 1; i <= NR - keep; i++) print a[i] }')
  for d in $held; do rm -rf "$d" && echo "STEP cleanup removed $d" >> "$S/log"; done
}
# Usable RAM in kB, as install_webui.py counts it. The hub's 2.6.31 kernel has
# no MemAvailable. Cached would also count the tmpfs files this update stages,
# so credit only free memory plus what the kernel can reclaim: inactive file
# cache and reclaimable slab.
usable_kb() { awk '/^MemFree:|^Inactive\(file\):|^SReclaimable:/ {s += $2} END {print s + 0}' "$R/proc/meminfo"; }
# Paths a process has open right now: the program it runs (/proc/<pid>/exe)
# and the script its shell is reading (/proc/<pid>/fd/*). Replacing such a
# file does not give its old copy's flash back until that process stops.
held_targets() {
  for e in "$R"/proc/[0-9]*/exe "$R"/proc/[0-9]*/fd/*; do
    t=$(ls -l "$e" 2>/dev/null | sed 's/.* -> //; s/ (deleted)$//')
    case "$t" in /*) echo "$t" ;; esac
  done
}
# Sized and linked with applets the stock 2.x hub's BusyBox 1.13 also has
# (no wc, no readlink there; they arrive with 3.0's slim root, but this
# script must also update hubs still on 2.x).
size_of() { ls -l "$1" 2>/dev/null | awk '{print $5}'; }
# The flash forecast of the one-file-at-a-time install, line for line
# install_webui.py sequential_flash_plan (tools/installer_contract_smoke.py
# runs the same vectors through both). stdin: per file in plan order,
# "<new flash> <new bytes> <old bytes> <held 0|1> <replace 0|1> <stoppable 0|1>";
# $1 the free flash now. Prints how many bytes short the install is (0: fits).
# Tier 1 needs the whole new copy plus margin; tier 2 (a replace, old copy
# freed first) only the growth plus margin. A held-open file keeps its old
# flash after a tier-1 rename; a held binary is freed first instead.
flash_plan_short() {
  awk -v avail="$1" -v mb="$FLASH_MARGIN_BYTES" -v mp="$FLASH_MARGIN_PERCENT" '
    { est = $1; oldf = ($2 > 0) ? int(est * $3 / $2) : 0; held = $4 + 0; rep = $5 + 0; stop = $6 + 0
      if (est == 0) { cur += oldf; net += oldf; next }
      marg = mb + int(est * mp / 100)
      need1 = est + marg
      grow = est - oldf; if (grow < 0) grow = 0
      need2 = rep ? grow + marg : need1
      credit = oldf
      if (held && stop && rep && cur >= need2) need = need2
      else if (cur >= need1) { need = need1; if (held) credit = 0 }
      else need = need2
      if (need - net > req) req = need - net
      net += credit - est; cur += credit - est }
    BEGIN { cur = avail; net = 0; req = 0 }
    END { short = req - avail; if (short < 0) short = 0; printf "%d\n", short }'
}
# A held-open file whose old copy may be freed first by stopping its program:
# a binary in /data/codex/bin (install_webui.py held_binary).
held_binary() { case "$1" in "$R/data/codex/bin/"*|/data/codex/bin/*) return 0 ;; esac; return 1; }
link_target_of() { ls -l "$1" 2>/dev/null | sed 's/.* -> //'; }

# Temp names of the post-install wiring (see reserve_wiring in apply).
# Swept at apply start and by the cleanup command, never by
# cleanup_legacy: prune_backups_to_one re-runs that mid-install, after
# the temps are reserved, and must not delete them.
wiring_cleanup_temps() {
  rm -f "$R/data/codex/bin/dropbear.codex-new-link" "$R/data/codex/bin/dropbearkey.codex-new-link" \
        "$R/data/codex/repair_remote_maps.codex-new"
}

# #575: trim an oversized /data/codex/last-boot.log. rc1's breadcrumb never
# trimmed, so hubs updating from it arrive with a multi-MB log that filled
# /data; the hub measures "almost no flash" while most of it is this junk.
# Runs as the first thing status does on the hub (the desktop update's first
# hub command) and before apply's flash preflight. Memory is bounded by the
# cap, never by the file (two counting passes, no arrays: the whole file is
# never held in memory); a completely full /data still recovers: when the
# rewrite is refused, the kept tail is already in RAM, the oversized original
# is removed (freeing the flash jffs2 would not give the rewrite) and only
# the tail is written back. Echoes "flash_log_freed_kb N" when it freed
# something.
# Same command as TRIM_BREADCRUMB_COMMAND in install_webui.py and
# $TrimBreadcrumbCommand in install_webui.ps1.
trim_breadcrumb_log() {
  f=$R/data/codex/last-boot.log
  [ -f "$f" ] || return 0
  n=$(size_of "$f")
  case "$n" in ''|*[!0-9]*) return 0 ;; esac
  [ "$n" -le 32768 ] && return 0
  t=$R/var/volatile/codex-breadcrumb.keep
  awk -v max=32768 'FNR == NR { total += length($0) + 1; next }
    { bytes = length($0) + 1; cum += bytes
      if (!started && cum - bytes >= total - max) started = 1
      if (started) print }' "$f" "$f" > "$t" 2>/dev/null || return 0
  if ! cat "$t" > "$f" 2>/dev/null; then
    [ "$n" -gt 262144 ] || { rm -f "$t"; return 0; }
    rm -f "$f" || { rm -f "$t"; return 0; }
    cat "$t" > "$f" 2>/dev/null || rm -f "$f"
  fi
  rm -f "$t"
  m=$(size_of "$f")
  case "$m" in ''|*[!0-9]*) m=0 ;; esac
  [ "$n" -gt "$m" ] && echo "flash_log_freed_kb $(( (n - m + 1023) / 1024 ))"
  return 0
}

# Whether the post-install wiring is in place: both Dropbear links point
# at dropbearmulti and it is executable. init.sh starts SSH only when
# /data/codex/bin/dropbear is executable, so "broken" here means no SSH
# after the next reboot even when every payload file is current (the
# rc2 Hub 1 half-install). The app uses it to rerun apply for wiring
# alone instead of reporting the hub already current.
wiring_state() {
  [ -x "$R/data/codex/bin/dropbearmulti" ] || { echo broken; return; }
  [ "$(link_target_of "$R/data/codex/bin/dropbear")" = "dropbearmulti" ] || { echo broken; return; }
  [ "$(link_target_of "$R/data/codex/bin/dropbearkey")" = "dropbearmulti" ] || { echo broken; return; }
  echo ok
}

# Linux 6.18 (and Layout R, where mtd5 is "store" with no "cache" partition)
# has no dedicated /cache flash partition: 6.18 mounts /cache on tmpfs (RAM)
# or /data. Never treat /cache as off-RAM flash there.
kernel_6_or_layout_r() {
  osrel=
  if [ -r "$R/proc/sys/kernel/osrelease" ]; then
    osrel=$(cat "$R/proc/sys/kernel/osrelease" 2>/dev/null)
  elif [ -z "$R" ]; then
    osrel=$(uname -r 2>/dev/null)
  fi
  case "$osrel" in
    6.*|7.*|8.*|9.*|[1-9][0-9].*) return 0 ;;
  esac
  if [ -r "$R/proc/mtd" ] && grep -q '"store"' "$R/proc/mtd" 2>/dev/null &&
     ! grep -q '"cache"' "$R/proc/mtd" 2>/dev/null; then
    return 0
  fi
  return 1
}

status() {
  # #575 first: an oversized boot log is trimmed before anything is measured
  # or swept, so a hub that rc1's log filled is repaired in the same command
  # the app already runs first on every update.
  trim_breadcrumb_log
  cleanup_stale_stages
  held=$(held_targets)
  for d in "$@"; do
    if [ -f "$R$d" ]; then
      echo "file $(md5_of "$R$d") $d"
      # #453: the app needs the size of what it would roll back, to decide
      # before uploading whether RAM or /cache flash can hold this update.
      echo "file_size $(size_of "$R$d") $d"
      # rc4 hub-VM gate: a file a running process has open keeps its old
      # copy's flash after a tier-1 rename, so the planner must not count
      # that flash as freed by replacing it.
      # An exact line match: the stock BusyBox grep has no -x (grep -Fxq
      # failed on every hub, so no file ever counted as held open).
      echo "$held" | awk -v p="$d" '$0 == p { f = 1 } END { exit !f }' && echo "held_open $d"
    else
      echo "file absent $d"
    fi
  done
  echo "memfree_kb $(usable_kb)"
  echo "wiring $(wiring_state)"
  if kernel_6_or_layout_r; then echo "cache_flash no"; else echo "cache_flash yes"; fi
  if [ -f "$R/data/codex/hub_id" ]; then echo "hub_id yes"; else echo "hub_id no"; fi
  if [ -f "$R/etc/melodious-off" ] || [ -f "$R/data/codex/melodious-off" ]; then echo "melodious off"; fi
}

# Whether an apply for stage $1 is running now. Full command lines come
# from /proc where there is one (the hub, Linux); elsewhere ps answers.
stage_apply_running() {
  for c in /proc/[0-9]*/cmdline; do
    [ -f "$c" ] || continue
    if tr '\000' ' ' < "$c" 2>/dev/null | grep -q "[h]ub_update.sh apply $1"; then return 0; fi
  done
  # Bare ps shows only this terminal's processes on some hosts; ask for all
  # where ps supports it, and fall back to bare ps where it does not.
  if ps -ax -o command= 2>/dev/null | grep -q "[h]ub_update.sh apply $1"; then return 0; fi
  ps 2>/dev/null | grep "[h]ub_update.sh apply $1" >/dev/null 2>&1
}

# A stage whose post-update reboot never happened stays in RAM (32 MB hubs
# notice). status runs at the start of every desktop update, so it sweeps
# stale stages then. Never removed: the stage this script runs from (the
# caller's own), a stage a running apply owns, a stage whose log has no
# RESULT yet (an apply still running or crashed mid-way may still need its
# rollback copies), and a rollback-failed stage (kept for the installer).
# A stage with no log was never applied; with no apply owning it (checked
# above) removing it frees RAM without changing anything on the hub.
cleanup_stale_stages() {
  own=$(cd -P "$(dirname "$0")" 2>/dev/null && pwd -P)
  for root in "$R/var/volatile" "$R/cache"; do
    for d in "$root"/codex-update-*; do
      [ -d "$d" ] || continue
      valid_update_stage "$d" || continue
      [ "$d" = "$own" ] && continue
      stage_apply_running "$d" && continue
      if [ -f "$d/log" ]; then
        grep -q '^RESULT rollback-failed' "$d/log" 2>/dev/null && continue
        grep -q '^RESULT ' "$d/log" 2>/dev/null || continue
      fi
      rm -rf "$d"
    done
  done
  # A /cache stage install_webui.py or .ps1 left when it crashed (#453): its
  # own sweep runs only when it runs again, and on /cache it holds flash a
  # stock firmware download needs. Only that exact name shape, as the
  # installers' own sweep (sweep_cache_stages); a stage a process has a
  # file open in is left alone.
  for d in "$R/cache"/codex-install-*; do
    [ -d "$d" ] && [ ! -L "$d" ] || continue
    case "${d#"$R/cache/codex-install-"}" in ''|*[!a-z0-9]*) continue ;; esac
    held_targets | awk -v p="$d/" 'index($0, p) == 1 { f = 1 } END { exit !f }' && continue
    rm -rf "$d"
  done
}

# A stage is one of the app's own codex-update-<stamp> folders, in RAM
# (/var/volatile) or, on a RAM-short hub (#453), on /cache flash.
valid_update_stage() {
  case "$1" in
    "$R/var/volatile/codex-update-"*) name=${1#"$R/var/volatile/codex-update-"} ;;
    "$R/cache/codex-update-"*) name=${1#"$R/cache/codex-update-"} ;;
    *) return 1 ;;
  esac
  case "$name" in
    ''|*[!a-zA-Z0-9_-]*) return 1 ;;
  esac
  # Physical paths reject both a symlink at the stage and one in its parents.
  [ "$(cd -P "$1" 2>/dev/null && pwd -P)" = "$1" ]
}

# Whether this stage is on flash (/cache) rather than in RAM: its rollback
# copies then cost the hub no memory at all.
stage_on_flash() {
  kernel_6_or_layout_r && return 1
  case "$1" in
    "$R/cache/codex-update-"*) return 0 ;;
  esac
  return 1
}

apply() {
  S=$1
  if ! valid_update_stage "$S"; then
    echo "Invalid hub update staging folder: $S" >&2
    return 2
  fi
  LOG=$S/log
  PLAN=$S/plan
  # The app reads this from /data after a reboot: the RAM staging log is
  # gone by then. It carries this stage's name so a result left by an
  # earlier update can never be mistaken for this run's.
  RESULT_FILE=$R/data/codex/.hub-update-result
  say() { echo "$*" >> "$LOG"; }
  _result_printed=""
  result() {
    say "RESULT $*"
    _result_printed=1
    # Supervision resumes with the result, except on the reboot path:
    # the hub is about to restart anyway and RAM clears the hold.
    if [ "${1:-}" != ok ] || [ "${2:-}" != reboot ]; then webui_hold_clear; fi
    if [ "${1:-}" = ok ] && [ "${2:-}" = reboot ]; then
      # Best effort: the app also verifies the files after the reboot, so a
      # full /data cannot turn an installed update into a false success.
      ( umask 077; echo "RESULT $*"; echo "stage ${S##*/}" ) > "$RESULT_FILE.tmp" 2>/dev/null &&
        mv -f "$RESULT_FILE.tmp" "$RESULT_FILE" 2>/dev/null
    fi
  }
  # No path out of apply may end without a RESULT line for the app: a
  # failed redirection on a special builtin (:, ., exec, set...) exits a
  # non-interactive shell at once, which is how the Hub 1 install died at
  # the wiring step with the app waiting on a RESULT that never came. An
  # EXIT trap still runs on that exit and files the failure. (kill -9
  # cannot be trapped; a power loss keeps its staging for the rerun.)
  trap 'if [ -z "$_result_printed" ]; then echo "RESULT failed The hub update stopped unexpectedly. Staging kept at $S for the installer." >> "$LOG" 2>/dev/null; fi' 0
  # The staged files and rollback copies sit in RAM. Drop them once a result
  # is final and nothing needs them, so a refused update doesn't leave them
  # behind (plan and log stay for the app). rollback-failed keeps them.
  release_staging() { rm -rf "$S/files" "$S/rb" "$S/plugins" "$S/handoff"; wiring_cleanup_temps; }

  rollback() {
    local ok dest name est old newsz oldf delta i ord restored attempt
    say "STEP rolling back"
    ok=1
    # Newest first, then the files whose restore gives back the most flash
    # first (the new copy's flash minus the original's): the space a restore
    # frees is there before a file whose original is bigger than its
    # replacement needs it. The index keeps newest-first among equals.
    ord=""
    i=0
    for dest in $(sed -n '1!G;h;$p' "$S/done" 2>/dev/null); do
      name=$(grep " $dest\$" "$PLAN" | awk '{print $4}')
      est=$(flash_est "$S" "$name")
      old=0; [ -f "$dest" ] && old=$(size_of "$dest")
      newsz=$(size_of "$S/files/$name"); [ -n "$newsz" ] || newsz=1
      oldf=0; [ -n "$est" ] && oldf=$((est * ${old:-0} / newsz))
      delta=0; [ -n "$est" ] && delta=$((est - oldf))
      ord="$ord$delta $i $dest
"
      i=$((i + 1))
    done
    for dest in $(echo "$ord" | awk '{ a[NR] = $0; d[NR] = $1; ix[NR] = $2 }
      END { for (i = 2; i <= NR; i++) { v = a[i]; dv = d[i]; iv = ix[i]; j = i - 1
              while (j > 0 && (d[j] < dv || (d[j] == dv && ix[j] > iv))) { a[j + 1] = a[j]; d[j + 1] = d[j]; ix[j + 1] = ix[j]; j-- }
              a[j + 1] = v; d[j + 1] = dv; ix[j + 1] = iv }
            for (i = 1; i <= NR; i++) { split(a[i], p, " "); print p[3] } }'); do
      name=$(grep " $dest\$" "$PLAN" | awk '{print $4}')
      if [ -f "$S/rb/$name" ]; then
        # A rollback runs when flash has just run out, so it must not need
        # free flash: first the original beside the new copy and a rename
        # (atomic); when that has no room, remove the new copy first — its
        # flash pays for the original — but only once the rollback copy is
        # checked against the original's MD5. The file is absent for a
        # moment, never partial, and retried after a pause for the erase
        # blocks to be reported again.
        rm -f "$dest.codex-rb"
        if cp -p "$S/rb/$name" "$dest.codex-rb" && mv -f "$dest.codex-rb" "$dest"; then
          :
        else
          rm -f "$dest.codex-rb"
          restored=0
          attempt=0
          while [ "$restored" = 0 ] && [ "$attempt" -lt 3 ]; do
            if [ "$(md5_of "$S/rb/$name")" = "$(cat "$S/rb/$name.md5")" ] &&
               rm -f "$dest.codex-rb" "$dest" &&
               cp -p "$S/rb/$name" "$dest.codex-rb" && mv -f "$dest.codex-rb" "$dest"; then
              restored=1
            else
              rm -f "$dest.codex-rb"
              attempt=$((attempt + 1))
              [ "$attempt" -lt 3 ] && sleep "${HUB_FLASH_SETTLE:-2}"
            fi
          done
          [ "$restored" = 1 ] || ok=0
        fi
        [ "$(md5_of "$dest")" = "$(cat "$S/rb/$name.md5")" ] || ok=0
      elif [ -f "$S/rb/$name.absent" ]; then
        rm -f "$dest" || ok=0
      else
        ok=0
      fi
    done
    [ "$ok" = 1 ]
  }

  remove_new_copies() {
    local md5 mode reboot name dest
    while read md5 mode reboot name dest; do rm -f "$dest.codex-new"; done < "$PLAN"
  }

  # codex_webui supervision stand-aside (payload/scripts/recovery_ap.sh):
  # the same RAM hold the other installers write. While it is there the
  # recovery monitor does nothing and counts no restart, so the old copy
  # can never come back mid-update; its expiry (uptime + 900 seconds)
  # covers an update that stopped mid-way. Written before the replace
  # loop and again here, removed once the new copy is running (and on
  # every non-reboot result). On a test root ($R set) there is no monitor.
  webui_hold_set() {
    [ -n "$R" ] && return 0
    awk '{ print int($1) + 900 }' /proc/uptime > /var/run/codex-webui-hold 2>/dev/null || : > /var/run/codex-webui-hold
  }
  webui_hold_clear() {
    [ -n "$R" ] && return 0
    rm -f /var/run/codex-webui-hold
  }

  start_services() {
    HUB_ID=$(cat /data/codex/hub_id 2>/dev/null)
    webui_hold_set
    killall codex_webui 2>/dev/null
    killall codex_bthid_keyboard 2>/dev/null
    if ! ps | grep '[o]ffline_egress_guard.sh monitor' >/dev/null 2>&1; then
      /data/codex/offline_egress_guard.sh monitor >> /var/volatile/codex-init.log 2>&1 &
    fi
    if ! ps | grep '[d]ropbear' >/dev/null 2>&1; then /usr/sbin/dropbear -R -p 22; fi
    mkdir -p /cache/bin
    # Temp name + rename, never ln -sf (which unlinks the working link
    # before recreating it): a full flash keeps the old link.
    rm -f /cache/bin/bthid_keyboard.codex-new-link
    ln -s /data/codex/bin/codex_bthid_keyboard /cache/bin/bthid_keyboard.codex-new-link 2>/dev/null &&
      mv -f /cache/bin/bthid_keyboard.codex-new-link /cache/bin/bthid_keyboard 2>/dev/null ||
      rm -f /cache/bin/bthid_keyboard.codex-new-link
    /data/codex/bin/codex_webui 8080 >> /var/volatile/codex-init.log 2>&1 &
    webui_hold_clear
    # What the setup doesn't use doesn't run (docs/ARCHITECTURE.md, "What runs
    # while the hub is idle"): the Bluetooth text runtime is restarted only on
    # a hub with a keyboard target, the same three files init.sh's
    # bt_keyboard_configured reads.
    if [ -s /data/codex/bthid_target ] || [ -s /data/codex/bthid_profile ] ||
      tr ',' '\n' 2>/dev/null < /data/codex/bt-devices.json | grep bdaddr >/dev/null 2>&1; then
      /data/codex/bin/codex_bthid_keyboard >> /var/volatile/codex-init.log 2>&1 &
    fi
    sleep 1
    if [ -n "$HUB_ID" ]; then
      /data/codex/bin/codex_hbus "$HUB_ID" "harmony.automation?discover" '{"gatewayType":"codexactivity"}' >> /var/volatile/codex-init.log 2>&1
      /data/codex/bin/codex_hbus "$HUB_ID" "harmony.automation?discover" '{"gatewayType":"codexmqtt"}' >> /var/volatile/codex-init.log 2>&1
    fi
  }

  healthy() {
    i=0
    while [ "$i" -lt "$HEALTH_WAIT" ]; do
      if grep ":$HEALTH_PORT_HEX 00000000:0000 0A" /proc/net/tcp >/dev/null 2>&1; then return 0; fi
      sleep 1
      i=$((i + 1))
    done
    return 1
  }

  # Post-install wiring: the Dropbear links in /data/codex/bin and the
  # repair_remote_maps flag codexactivity.lua reads after boot (and then
  # deletes). Both are finished by renaming a pre-created temp name into
  # place, so the working link/file is never unlinked first: on a full
  # flash the old `ln -sf` destroyed both Dropbear links (no SSH after the
  # next reboot) and the bare `: > flag` after it exited the shell with
  # no RESULT. A link that is already right needs no temp at all, and a
  # failed wiring step leaves every existing link and file untouched.
  # Create the temp wiring files before the install loop: their flash
  # nodes are the wiring's budget in the low-flash planner. If they do
  # not fit, the caller prunes backup generations and retries while
  # nothing is installed yet; the wiring step itself then needs no new
  # flash nodes, only renames. A flag already present (repair pending)
  # and links already correct reserve nothing.
  reserve_wiring() {
    mkdir -p "$R/data/codex/bin" "$R/etc/dropbear" "$R/home/root/.ssh" \
             "$R/data/codexmqtt" "$R/pkg/codexactivity" "$R/pkg/codexmqtt" "$R/pkg/haautomation" || return 1
    for d in dropbear dropbearkey; do
      if [ "$(link_target_of "$R/data/codex/bin/$d")" != "dropbearmulti" ]; then
        rm -f "$R/data/codex/bin/$d.codex-new-link"
        ln -s dropbearmulti "$R/data/codex/bin/$d.codex-new-link" || return 1
      fi
    done
    if [ ! -f "$R/data/codex/repair_remote_maps" ]; then
      rm -f "$R/data/codex/repair_remote_maps.codex-new"
      cp /dev/null "$R/data/codex/repair_remote_maps.codex-new" || return 1
    fi
    return 0
  }

  # Rename the reserved temps into place. Any failure returns non-zero
  # with the existing links and flag untouched.
  apply_wiring() {
    for d in dropbear dropbearkey; do
      if [ "$(link_target_of "$R/data/codex/bin/$d")" != "dropbearmulti" ]; then
        mv -f "$R/data/codex/bin/$d.codex-new-link" "$R/data/codex/bin/$d" || return 1
      fi
    done
    if [ ! -f "$R/data/codex/repair_remote_maps" ]; then
      mv -f "$R/data/codex/repair_remote_maps.codex-new" "$R/data/codex/repair_remote_maps" || return 1
    fi
    chmod 600 "$R/data/codexmqtt/config.json" 2>/dev/null
    return 0
  }

  say "STEP checking"
  if [ ! -f "$R/data/codex/hub_id" ]; then
    release_staging
    result refused "This hub has no Melodious setup yet (/data/codex/hub_id). Install it once with the installer."
    return 1
  fi
  if [ -f "$R/etc/melodious-off" ] || [ -f "$R/data/codex/melodious-off" ]; then
    release_staging
    result refused "Melodious is turned off on this hub. Run with --turn-on to turn it back on first."
    return 1
  fi
  while read md5 mode reboot name dest; do
    if [ "$(md5_of "$S/files/$name")" != "$md5" ]; then
      release_staging
      result nothing-changed "The copy of $dest sent to the hub is damaged. Nothing changed."
      return 1
    fi
  done < "$PLAN"

  # Rollback copies live next to the staged files: in RAM for a /var/volatile
  # stage, on flash for a /cache stage (#453), where they cost no memory.
  # The spare-RAM margin protects the apply itself (this shell, SSH, the
  # cp/mv/md5sum it forks, and the engine staying resident), not the staged
  # bytes: with a flash stage those cost no memory, so 1 MiB is the floor
  # that keeps them running; a RAM stage needs its rollback copies plus the
  # full 4 MiB margin on top, as install_webui.py's RAM_MARGIN_BYTES does.
  # (rc4 hub-VM gate: a fixed 4 MiB floor here refused every /cache update
  # on a loaded 32 MB hub, after the files had already been sent.)
  need=0
  while read md5 mode reboot name dest; do
    [ -f "$dest" ] && need=$((need + $(size_of "$dest")))
  done < "$PLAN"
  free=$(usable_kb)
  ram_need=1024
  stage_on_flash "$S" || ram_need=$((need / 1024 + 4096))
  if [ "$ram_need" -gt "$free" ]; then
    release_staging
    result nothing-changed "The hub doesn't have enough free memory for a safe update (${free} kB free, ${ram_need} kB needed). Nothing changed."
    return 1
  fi

  cleanup_legacy "$S"

  # #575: trim an oversized boot log before the flash preflight measures, so
  # the update is judged on the hub's real flash and not on rc1's leftover
  # junk (and a hub that has been rebooting every few minutes is repaired
  # inside this one command).
  _freed=$(trim_breadcrumb_log)
  [ -n "$_freed" ] && say "STEP cleanup trimmed an oversized last-boot.log: ${_freed#flash_log_freed_kb } KB freed"

  # Flash preflight (#452), before anything is written: walk the plan one
  # file at a time with each old copy freed first (the least a step can
  # need: its growth plus the margin) from the flash measured now. If
  # that is short, prune backups to the newest generation and measure
  # again; if it is still short, refuse with the shortfall. Skipped when
  # the app sent no probe or no estimates.
  # Optional whole-update flash preflight already passed before batch 1.
  pruned=0
  [ -f "$S/pruned" ] && pruned=1
  if [ ! -f "$S/preflight-ok" ]; then
    # The app sent the probe and estimates, but the probe gives no answer: that
    # is not a measurement. Refuse rather than guess (rc3 virtual test, finding
    # 4); an app that sent no probe keeps the old write-and-see behaviour.
    if [ -x "$S/codex_flash_free" ] && [ -f "$S/flash" ] && [ -s "$PLAN" ] && [ -z "$(flash_avail "$S")" ]; then
      release_staging
      result nothing-changed "The hub's free flash couldn't be measured, so the update can't tell whether it fits. Restart the hub and try again. Nothing changed."
      return 1
    fi
    flash_short() {
      fs_avail=$(flash_avail "$S")
      [ -n "$fs_avail" ] || { echo 0; return; }
      held_dests=$(held_targets)
      while read md5 mode reboot name dest; do
        est=$(flash_est "$S" "$name")
        [ -n "$est" ] || continue
        old=0
        [ -f "$dest" ] && old=$(size_of "$dest")
        held=0
        echo "$held_dests" | awk -v p="$dest" '$0 == p { f = 1 } END { exit !f }' && held=1
        rep=0; [ -f "$dest" ] && rep=1
        stop=0; held_binary "$dest" && stop=1
        echo "$est $(size_of "$S/files/$name") ${old:-0} $held $rep $stop"
      done < "$PLAN" | flash_plan_short "$fs_avail"
    }
    short=$(flash_short)
    if [ "${short:-0}" -gt 0 ]; then
      say "STEP pruning backup generations to the newest one (not enough flash)"
      prune_backups_to_one "$S"
      pruned=1
      flash_avail_settled "$S" 5242880 >/dev/null
      short=$(flash_short)
      if [ "${short:-0}" -gt 0 ]; then
        free=$(flash_avail "$S")
        release_staging
        result nothing-changed "The hub doesn't have enough free flash for this update: it is about $(( (short + 1023) / 1024 )) KB short ($(( ${free:-0} / 1024 )) KB free), even with older backup generations removed. Free space on the hub (remove the Extender package if you no longer use one), then try the update again. Nothing changed."
        return 1
      fi
    fi
  fi

  say "STEP backing up"
  if ! mkdir -p "$S/rb"; then
    release_staging
    result nothing-changed "Couldn't create the rollback folder. Nothing changed."
    return 1
  fi
  while read md5 mode reboot name dest; do
    if [ -f "$dest" ]; then
      old_md5=$(md5_of "$dest")
      if [ -n "$old_md5" ] && cp -p "$dest" "$S/rb/$name" &&
         [ "$(md5_of "$S/rb/$name")" = "$old_md5" ] &&
         echo "$old_md5" > "$S/rb/$name.md5"; then
        continue
      fi
    elif echo absent > "$S/rb/$name.absent"; then
      continue
    fi
    release_staging
    result nothing-changed "Couldn't make a safe copy of $dest. Nothing changed."
    return 1
  done < "$PLAN"

  # Bounded handoff backup in RAM (#411: no flash while the install runs,
  # so a hub with little free flash is not charged for it; saved to flash
  # after the install is in place, below). Intermediate batches of a batched
  # update skip handoff so they neither consume flash nor rotate backups
  # before the final batch runs.
  if [ ! -f "$S/no-handoff" ]; then
    mkdir -p "$S/handoff"
    tot=0
    for p in $HANDOFF_PATHS; do
      [ -f "$p" ] || continue
      sz=$(size_of "$p")
      if [ $((tot + sz)) -le "$HANDOFF_BUDGET" ]; then
        cp -p "$p" "$S/handoff/$(echo "$p" | sed 's#/#_#g')" && tot=$((tot + sz))
      fi
    done
  fi

  webui_hold_set

  # Replace files one at a time (#411): write and verify each
  # <dest>.codex-new, then rename it in, codex_webui last (plan order).
  # Peak flash is the largest single step, not every new copy at once.
  # A write that runs out of flash first prunes backups to the newest
  # generation and retries; a file whose new copy alone still does not
  # fit is freed first (verified RAM rollback copy exists), then written
  # and renamed in. Any failure rolls every touched file back from RAM.
  write_new() {
    cp "$S/files/$name" "$dest.codex-new" && chmod "$mode" "$dest.codex-new" &&
      [ "$(md5_of "$dest.codex-new")" = "$md5" ]
  }
  # Free the old copy of $dest before its new copy is written (tier 2).
  # Stop what runs it, then empty the file before removing it. Emptying
  # gives the flash back even while something still has the file open,
  # which removing alone does not (on Hub 1 a removed codex_webui kept its
  # 892 KB until the update ended, and the new copy ran out of flash).
  # While the old copy is still executing, emptying is refused ("Text
  # file busy"): wait for it to go, at most 15 s, killing it outright
  # after 5. If it never goes, nothing has been changed for this file.
  freed_any=0
  free_old_copy() {
    base=$(echo "$dest" | sed 's#.*/##')
    freed_any=1
    killall "$base" 2>/dev/null || true
    n=0
    until cp /dev/null "$dest" 2>/dev/null; do
      n=$((n + 1))
      [ "$n" -ge 15 ] && return 1
      [ "$n" -ge 5 ] && killall -9 "$base" 2>/dev/null
      sleep 1
    done
    echo "$dest" >> "$S/done"
    rm -f "$dest" || return 1
    say "STEP freed $dest (previous copy in RAM)"
    now=$(flash_avail "$S")
    [ -n "$now" ] && say "FLASH $dest freed free=$now"
    return 0
  }
  fail_rolled_back() {
    remove_new_copies
    if rollback; then
      # A freed file's program was stopped: start the services again on
      # the restored software (on the hub only; tests run under a root).
      if [ "$freed_any" = 1 ] && [ -z "$R" ]; then start_services; fi
      release_staging
      result rolled-back "The hub ran out of flash while writing $dest, so it went back to its previous software. Free space on the hub (delete older backup generations, keeping the newest, or remove the Extender package if you no longer use one), then try the update again."
    else
      result rollback-failed "The hub ran out of flash while writing $dest and the old software couldn't be restored. Staging kept at $S for the installer."
    fi
  }

  # Budget the wiring before committing anything: create its temp files
  # now, while pruning backups can still make room with nothing installed.
  # Sweep temps a crashed earlier apply left first (cleanup_legacy is not
  # used for this: it re-runs mid-install when pruning, after the reserve).
  wiring_cleanup_temps
  if ! reserve_wiring; then
    say "STEP pruning backup generations to the newest one (not enough flash for the setup files)"
    prune_backups_to_one "$S"
    pruned=1
    if ! reserve_wiring; then
      release_staging
      result nothing-changed "The hub doesn't have enough free flash for the update's setup files, even after removing older backup generations. Free space on the hub (delete older backup generations, keeping the newest), then try the update again. Nothing changed."
      return 1
    fi
  fi

  say "STEP installing"
  if ! cp /dev/null "$S/done"; then
    result failed "Couldn't start the install record on the hub. Staging kept at $S for the installer."
    return 1
  fi
  prune_once() {
    [ "$pruned" = 0 ] || return 1
    pruned=1
    say "STEP pruning backup generations to the newest one (not enough flash)"
    prune_backups_to_one "$S"
  }
  held_now=$(held_targets)
  while read md5 mode reboot name dest; do
    mkdir -p "$(dirname "$dest")"
    tier2=0
    # Measure before every file (#452). A new copy the measured flash
    # cannot hold beside the old one is not attempted there: the old copy
    # is freed first. With no measurement the write itself decides.
    beside=1
    est=$(flash_est "$S" "$name")
    if [ -n "$est" ] && [ -f "$dest" ]; then
      need=$((est + $(flash_margin "$est")))
      now=$(flash_avail_settled "$S" "$need")
      if [ -n "$now" ]; then
        [ "$now" -lt "$need" ] && beside=0
        # A running binary: its old copy's flash comes back only once it
        # stops, so free it first (tier 2) as the preflight planned.
        if held_binary "$dest" && echo "$held_now" | awk -v p="$dest" '$0 == p { f = 1 } END { exit !f }'; then beside=0; fi
        say "FLASH $dest free=$now need=$need tier=$((2 - beside))"
      fi
    fi
    ok=0
    if [ "$beside" = 1 ]; then
      if write_new; then
        ok=1
      else
        rm -f "$dest.codex-new"
        if prune_once && write_new; then ok=1; else rm -f "$dest.codex-new"; fi
      fi
    fi
    if [ "$ok" = 0 ]; then
      if [ -f "$dest" ]; then
        free_old_copy || { fail_rolled_back; return 1; }
        tier2=1
        if ! write_new; then
          rm -f "$dest.codex-new"
          if ! prune_once || ! write_new; then fail_rolled_back; return 1; fi
        fi
      else
        fail_rolled_back
        return 1
      fi
    fi
    if ! mv -f "$dest.codex-new" "$dest"; then
      remove_new_copies
      if rollback; then
        release_staging
        result rolled-back "Couldn't put $dest in place, so the hub went back to its previous software."
      else
        result rollback-failed "Couldn't put $dest in place and couldn't restore everything. Staging kept at $S for the installer."
      fi
      return 1
    fi
    [ "$tier2" = 1 ] || echo "$dest" >> "$S/done"
  done < "$PLAN"

  # Save the RAM handoff backup to flash now the install is in place, in
  # the installer's format, pruned to the newest HANDOFF_KEEP generations
  # (1 when this install already pruned backups to free flash). Best
  # effort: if flash is full it stays discarded and the update stands.
  if [ ! -f "$S/no-handoff" ]; then
    hkeep=$HANDOFF_KEEP
    [ "$pruned" = 1 ] && hkeep=1
    stamp=$(date -u +%Y%m%d-%H%M%S)
    inc=$HANDOFF_ROOT/.incomplete-webui-handoff-$stamp
    saved=0
    if mkdir -p "$HANDOFF_ROOT" && mkdir "$inc"; then
      if cp "$S/handoff"/* "$inc"/ 2>/dev/null && mv "$inc" "$HANDOFF_ROOT/webui-handoff-$stamp"; then
        saved=1
        say "STEP handoff $HANDOFF_ROOT/webui-handoff-$stamp"
        # The hub's ls doesn't sort and it has no sort: order the stamps in awk
        # (oldest first) and list all but the newest $hkeep.
        old=$(ls -d "$HANDOFF_ROOT"/webui-handoff-* 2>/dev/null | grep '/webui-handoff-[0-9]\{8\}-[0-9]\{6\}$' |
          awk -v keep="$hkeep" '{ a[NR] = $0 } END {
            for (i = 2; i <= NR; i++) { v = a[i]; j = i - 1; while (j > 0 && a[j] > v) { a[j + 1] = a[j]; j-- } a[j + 1] = v }
            for (i = 1; i <= NR - keep; i++) print a[i] }')
        for d in $old; do rm -rf "$d"; done
      else
        rm -rf "$inc"
      fi
    fi
    [ "$saved" = 0 ] && say "STEP handoff discarded (not enough flash to keep it on the hub)"
  fi

  # Finish the wiring from the reserved temp files (renames only, so a
  # full flash cannot destroy the working Dropbear links). One
  # prune-and-retry, then roll back with a RESULT either way. There is
  # no sync to call afterwards: the stock BusyBox has no sync applet.
  if ! apply_wiring; then
    say "STEP pruning backup generations to the newest one (not enough flash for the setup files)"
    prune_backups_to_one "$S"
    if ! apply_wiring; then
      if rollback; then
        release_staging
        result rolled-back "Couldn't finish setting up the hub software (the Dropbear SSH links), so it went back to its previous software. Free space on the hub, then try the update again."
      else
        result rollback-failed "Couldn't finish setting up the hub software and couldn't restore everything. Staging kept at $S for the installer."
      fi
      return 1
    fi
  fi

  # First-party device plugins ride in the staging folder (RAM). They are
  # installed now, with the new plugin-service, while the old daemon they replace
  # still serves; it is retired only once nothing else can fail. A refusal puts
  # the previous software back with the old daemon untouched.
  plugins_installed=""
  if [ -d "$S/plugins" ]; then
    say "STEP plugins"
    if sh /data/codex/bundled_plugins.sh ensure "$S/plugins" >> "$LOG" 2>&1; then
      plugins_installed=1
    else
      sh /data/codex/bundled_plugins.sh undo "$S/plugins" >> "$LOG" 2>&1
      if rollback; then
        release_staging
        result rolled-back "The hub's LG webOS TV plugin couldn't be installed, so the hub went back to its previous software and kept controlling the TV the way it did."
      else
        result rollback-failed "The hub's LG webOS TV plugin couldn't be installed and the old software couldn't be restored. Staging kept at $S for the installer."
      fi
      return 1
    fi
  fi

  if [ -n "$(awk '$3 == 1' "$PLAN")" ]; then
    [ -n "$plugins_installed" ] && sh /data/codex/bundled_plugins.sh retire >> "$LOG" 2>&1
    # The files are installed: drop the staged copies and rollback copies
    # now, before the reboot. If the reboot silently fails, they would
    # otherwise sit in RAM until the next update (#338 follow-up).
    release_staging
    result ok reboot
    (sleep 3; /sbin/reboot || reboot) >/dev/null 2>&1 &
    return 0
  fi

  say "STEP restarting"
  start_services
  if healthy; then
    [ -n "$plugins_installed" ] && sh /data/codex/bundled_plugins.sh retire >> "$LOG" 2>&1
    release_staging
    result ok restarted
    return 0
  fi
  [ -n "$plugins_installed" ] && sh /data/codex/bundled_plugins.sh undo "$S/plugins" >> "$LOG" 2>&1
  if rollback; then
    start_services
    release_staging
    result rolled-back "The new hub software didn't start, so the hub went back to its previous software."
  else
    result rollback-failed "The new hub software didn't start and the old one couldn't be restored. Staging kept at $S for the installer."
  fi
  return 1
}

preflight() {
  S=$1
  if ! valid_update_stage "$S"; then
    echo "Invalid hub update staging folder: $S" >&2
    return 2
  fi
  LOG=$S/log
  say() { echo "$*" >> "$LOG"; }
  if [ ! -f "$R/data/codex/hub_id" ]; then
    echo "RESULT refused This hub has no Melodious setup yet (/data/codex/hub_id). Install it once with the installer."
    return 1
  fi
  if [ -f "$R/etc/melodious-off" ] || [ -f "$R/data/codex/melodious-off" ]; then
    echo "RESULT refused Melodious is turned off on this hub. Run with --turn-on to turn it back on first."
    return 1
  fi
  cleanup_legacy "$S"
  trim_breadcrumb_log >/dev/null
  if [ ! -x "$S/codex_flash_free" ] || [ ! -s "$S/flash_all" ]; then
    echo "RESULT ok preflight"
    return 0
  fi
  if [ -z "$(flash_avail "$S")" ]; then
    echo "RESULT nothing-changed The hub's free flash couldn't be measured, so the update can't tell whether it fits. Restart the hub and try again. Nothing changed."
    return 1
  fi
  all_flash_short() {
    fs_avail=$(flash_avail "$S")
    [ -n "$fs_avail" ] || { echo 0; return; }
    held_dests=$(held_targets)
    while read est newsz dest; do
      [ -n "$est" ] && [ -n "$dest" ] || continue
      old=0
      [ -f "$R$dest" ] && old=$(size_of "$R$dest")
      held=0
      echo "$held_dests" | awk -v p="$dest" '$0 == p { f = 1 } END { exit !f }' && held=1
      rep=0; [ -f "$R$dest" ] && rep=1
      stop=0; held_binary "$dest" && stop=1
      echo "$est $newsz ${old:-0} $held $rep $stop"
    done < "$S/flash_all" | flash_plan_short "$fs_avail"
  }
  pruned=0
  short=$(all_flash_short)
  if [ "${short:-0}" -gt 0 ]; then
    prune_backups_to_one "$S"
    pruned=1
    flash_avail_settled "$S" 5242880 >/dev/null
    short=$(all_flash_short)
    if [ "${short:-0}" -gt 0 ]; then
      free=$(flash_avail "$S")
      echo "RESULT nothing-changed The hub doesn't have enough free flash for this update: it is about $(( (short + 1023) / 1024 )) KB short ($(( ${free:-0} / 1024 )) KB free), even with older backup generations removed. Free space on the hub (remove the Extender package if you no longer use one), then try the update again. Nothing changed."
      return 1
    fi
  fi
  if [ "$pruned" = 1 ]; then
    echo "RESULT ok preflight pruned"
  else
    echo "RESULT ok preflight"
  fi
  return 0
}

case "${1:-}" in
  status) shift; status "$@" ;;
  preflight) preflight "$2" ;;
  apply) apply "$2" ;;
  flashplan) flash_plan_short "$2" ;;
  cleanup) mkdir -p "$2"; [ -f "$2/log" ] || cp /dev/null "$2/log"; cleanup_legacy "$2"; wiring_cleanup_temps ;;
  *) echo "usage: $0 status <dest>... | preflight <stage> | apply <stage> | cleanup <stage> | flashplan <free bytes>" >&2; exit 2 ;;
esac
