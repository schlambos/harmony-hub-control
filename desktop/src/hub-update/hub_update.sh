#!/bin/sh
# Melodious hub update, run ON THE HUB by the macOS app over SSH.
# The app has already downloaded the hub release from GitHub, checked it
# against the release's SHA256SUMS.txt, and copied the changed files into a
# private RAM staging folder with a plan. This script is the installer's
# transaction (install_webui.py), done on the hub so it finishes even if the
# phone drops off Wi-Fi:
#   verify every staged file -> check RAM -> rollback copies in RAM ->
#   bounded handoff backup on flash -> <dest>.codex-new copies (nothing live
#   changes if flash fills) -> rename into place, codex_webui last -> wiring ->
#   restart services and health-check :8080 (roll back on failure), or reboot
#   when boot scripts or plugins changed.
#
#   sh hub_update.sh status <dest>...  one "file <md5|absent> <dest>" line each,
#                                      then "memfree_kb N", "hub_id yes|no", and
#                                      "melodious off" if /etc/melodious-off is set;
#                                      first removes stale codex-update-* stages
#                                      no running update owns (see below)
#   sh hub_update.sh apply <stage>     <stage>/plan lines:
#                                      "<md5> <mode> <reboot 0|1> <name> <dest>",
#                                      files in <stage>/files/<name>; progress and
#                                      the final "RESULT ..." line go to <stage>/log
#
# BusyBox 1.13 on the hub: only cat cp mv rm chmod mkdir ln ls md5sum grep sed
# awk cut date dirname sleep ps killall reboot (no stat, mktemp, df, head, tail,
# wc, sort or printf).

set -u
R=${HUB_UPDATE_ROOT:-}
HANDOFF_ROOT=$R/data/codex-backups
HANDOFF_BUDGET=262144
HANDOFF_KEEP=3
# :8080 in /proc/net/tcp; tests may point the health check elsewhere.
HEALTH_PORT_HEX=${HEALTH_PORT_HEX:-1F90}
HEALTH_WAIT=${HEALTH_WAIT:-60}
HANDOFF_PATHS="/etc/init.d/rcS.local /opt/luaworks/tasks/connectserver/netservicestarter.lua /usr/sbin/dropbear /usr/sbin/dropbearkey /data/codex/hub_id /data/codex/cloud_blocker.conf /data/codex/offline_egress_guard.sh /data/codexmqtt/config.json /pkg/codexactivity/codexactivity.lua /pkg/codexactivity/manifest.json"

md5_of() { md5sum "$1" 2>/dev/null | cut -d' ' -f1; }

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
    old=$(ls -d "$R/data/codex/resource-backups"/$pat 2>/dev/null | awk -v keep=3 '{ a[NR] = $0 } END {
      for (i = 2; i <= NR; i++) { v = a[i]; j = i - 1; while (j > 0 && a[j] > v) { a[j + 1] = a[j]; j-- } a[j + 1] = v }
      for (i = 1; i <= NR - keep; i++) print a[i] }')
    for d in $old; do rm -rf "$d" && say "STEP cleanup removed $d"; done
  done
  for d in "$HANDOFF_ROOT"/.incomplete-webui-handoff-*; do
    [ -d "$d" ] || continue
    rm -rf "$d" && say "STEP cleanup removed $d"
  done
  if [ -f "$S/plan" ]; then
    while read md5 mode reboot name dest; do
      rm -f "$R$dest.codex-new" "$R$dest.codex-rb"
    done < "$S/plan"
  fi
}
# Usable RAM in kB, as install_webui.py counts it. The hub's 2.6.31 kernel has
# no MemAvailable. Cached would also count the tmpfs files this update stages,
# so credit only free memory plus what the kernel can reclaim: inactive file
# cache and reclaimable slab.
usable_kb() { awk '/^MemFree:|^Inactive\(file\):|^SReclaimable:/ {s += $2} END {print s + 0}' "$R/proc/meminfo"; }
size_of() { ls -l "$1" 2>/dev/null | awk '{print $5}'; }

status() {
  cleanup_stale_stages
  for d in "$@"; do
    if [ -f "$R$d" ]; then echo "file $(md5_of "$R$d") $d"; else echo "file absent $d"; fi
  done
  echo "memfree_kb $(usable_kb)"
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
  for d in "$R/var/volatile"/codex-update-*; do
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
}

valid_update_stage() {
  case "$1" in
    "$R/var/volatile/codex-update-"*) ;;
    *) return 1 ;;
  esac
  case "${1#"$R/var/volatile/codex-update-"}" in
    ''|*[!a-zA-Z0-9_-]*) return 1 ;;
  esac
  # Physical paths reject both a symlink at the stage and one in its parents.
  [ "$(cd -P "$1" 2>/dev/null && pwd -P)" = "$1" ]
}

apply() {
  S=$1
  if ! valid_update_stage "$S"; then
    echo "Invalid hub update staging folder: $S" >&2
    return 2
  fi
  LOG=$S/log
  PLAN=$S/plan
  say() { echo "$*" >> "$LOG"; }
  result() { say "RESULT $*"; }
  # The staged files and rollback copies sit in RAM. Drop them once a result
  # is final and nothing needs them, so a refused update doesn't leave them
  # behind (plan and log stay for the app). rollback-failed keeps them.
  release_staging() { rm -rf "$S/files" "$S/rb" "$S/plugins"; }

  rollback() {
    local ok dest name
    say "STEP rolling back"
    ok=1
    # newest first
    for dest in $(sed -n '1!G;h;$p' "$S/done" 2>/dev/null); do
      name=$(grep " $dest\$" "$PLAN" | awk '{print $4}')
      if [ -f "$S/rb/$name" ]; then
        cp -p "$S/rb/$name" "$dest.codex-rb" && mv -f "$dest.codex-rb" "$dest" || ok=0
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

  start_services() {
    HUB_ID=$(cat /data/codex/hub_id 2>/dev/null)
    killall codex_webui 2>/dev/null
    killall codex_bthid_keyboard 2>/dev/null
    if ! ps | grep '[o]ffline_egress_guard.sh monitor' >/dev/null 2>&1; then
      /data/codex/offline_egress_guard.sh monitor >> /var/volatile/codex-init.log 2>&1 &
    fi
    if ! ps | grep '[d]ropbear' >/dev/null 2>&1; then /usr/sbin/dropbear -R -p 22; fi
    mkdir -p /cache/bin
    ln -sf /data/codex/bin/codex_bthid_keyboard /cache/bin/bthid_keyboard
    /data/codex/bin/codex_webui 8080 >> /var/volatile/codex-init.log 2>&1 &
    /data/codex/bin/codex_bthid_keyboard >> /var/volatile/codex-init.log 2>&1 &
    # codex_androidtv's service loop restarts it with the new binary.
    killall codex_androidtv 2>/dev/null
    if [ -x /data/codex/androidtv_service.sh ]; then /data/codex/androidtv_service.sh >/dev/null 2>&1 & fi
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

  # Rollback copies live in RAM next to the staged files: keep 4 MiB spare.
  need=0
  while read md5 mode reboot name dest; do
    [ -f "$dest" ] && need=$((need + $(size_of "$dest")))
  done < "$PLAN"
  free=$(usable_kb)
  if [ $((need / 1024 + 4096)) -gt "$free" ]; then
    release_staging
    result nothing-changed "The hub doesn't have enough free memory for a safe update (${free} kB free). Nothing changed."
    return 1
  fi

  cleanup_legacy "$S"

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

  # Bounded handoff backup on flash, the installer's format, newest 3 kept.
  stamp=$(date -u +%Y%m%d-%H%M%S)
  inc=$HANDOFF_ROOT/.incomplete-webui-handoff-$stamp
  if mkdir -p "$HANDOFF_ROOT" && mkdir "$inc"; then
    tot=0
    for p in $HANDOFF_PATHS; do
      [ -f "$p" ] || continue
      sz=$(size_of "$p")
      if [ $((tot + sz)) -le "$HANDOFF_BUDGET" ]; then
        cp -p "$p" "$inc/$(echo "$p" | sed 's#/#_#g')" && tot=$((tot + sz))
      fi
    done
    if mv "$inc" "$HANDOFF_ROOT/webui-handoff-$stamp"; then
      say "STEP handoff $HANDOFF_ROOT/webui-handoff-$stamp"
      # The hub's ls doesn't sort and it has no sort: order the stamps in awk
      # (oldest first) and list all but the newest HANDOFF_KEEP.
      old=$(ls -d "$HANDOFF_ROOT"/webui-handoff-* 2>/dev/null | grep '/webui-handoff-[0-9]\{8\}-[0-9]\{6\}$' |
        awk -v keep="$HANDOFF_KEEP" '{ a[NR] = $0 } END {
          for (i = 2; i <= NR; i++) { v = a[i]; j = i - 1; while (j > 0 && a[j] > v) { a[j + 1] = a[j]; j-- } a[j + 1] = v }
          for (i = 1; i <= NR - keep; i++) print a[i] }')
      for d in $old; do rm -rf "$d"; done
    else
      rm -rf "$inc"
    fi
  fi

  say "STEP writing"
  while read md5 mode reboot name dest; do
    mkdir -p "$(dirname "$dest")"
    if ! cp "$S/files/$name" "$dest.codex-new" || ! chmod "$mode" "$dest.codex-new" ||
       [ "$(md5_of "$dest.codex-new")" != "$md5" ]; then
      remove_new_copies
      release_staging
      result nothing-changed "Couldn't write $dest (is the hub's storage full?). Nothing changed."
      return 1
    fi
  done < "$PLAN"

  say "STEP installing"
  : > "$S/done"
  while read md5 mode reboot name dest; do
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
    echo "$dest" >> "$S/done"
  done < "$PLAN"

  mkdir -p /data/codex/bin /etc/dropbear /home/root/.ssh /data/codexmqtt /pkg/codexactivity /pkg/codexmqtt
  ln -sf dropbearmulti /data/codex/bin/dropbear
  ln -sf dropbearmulti /data/codex/bin/dropbearkey
  chmod 600 /data/codexmqtt/config.json 2>/dev/null
  : > /data/codex/repair_remote_maps
  /bin/busybox sync 2>/dev/null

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

case "${1:-}" in
  status) shift; status "$@" ;;
  apply) apply "$2" ;;
  cleanup) mkdir -p "$2"; : >> "$2/log"; cleanup_legacy "$2" ;;
  *) echo "usage: $0 status <dest>... | apply <stage> | cleanup <stage>" >&2; exit 2 ;;
esac
