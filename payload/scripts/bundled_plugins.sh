#!/bin/sh
# First-party device plugins that ship inside a Melodious release.
#
#   bundled_plugins.sh ensure <dir>   install every <dir>/*.mpk (or leave it, if
#                                     the hub already runs it)
#   bundled_plugins.sh retire         stop and delete the daemon each installed
#                                     plugin replaced
#   bundled_plugins.sh undo <dir>     put back what `ensure` changed (an update
#                                     that is being rolled back): remove a plugin
#                                     it installed fresh, step an upgraded one
#                                     back a generation, touch nothing else
#
# Run on the hub by the installers and by the app update, after the new
# plugin-service is in place. The packages are never kept on flash: <dir> is the
# update's RAM staging folder, and plugin-service keeps only the installed copy.
#
# The three steps are separate so the old daemon is only touched once
# everything else has worked:
#
#   ensure  - `plugin-service --ensure` copies the old store, probes the new
#             worker and only then publishes it. A refusal (exit 1: no flash,
#             no memory, a worker that does not start) leaves the old software
#             exactly as it was, still running; the caller puts the previous
#             files back, as for any failed step.
#   retire  - only after the update has otherwise succeeded: the daemon and the
#             script that respawns it go, because an installed plugin and the
#             old daemon would both want port 8096 and the same TVs.
#
# BusyBox 1.13 on the hub: no stat, mktemp or grep -E.
# Like every Melodious script: nothing runs while Melodious is turned off.
if [ -f /etc/melodious-off ]; then
  echo "error=Melodious is turned off on this hub"
  exit 1
fi
PS=${PLUGIN_SERVICE:-/data/codex/bin/plugin-service}
CODEX_DIR=${CODEX_DIR:-/data/codex}
PATH=/data/codex/bin:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin
export PATH

installed() {
  "$PS" --list 2>/dev/null | grep "\"id\":\"$1\"" >/dev/null 2>&1
}

ensure() {
  dir=$1
  [ -d "$dir" ] || { echo "error=no such folder $dir"; return 1; }
  [ -x "$PS" ] || { echo "error=plugin-service is not installed"; return 1; }
  found=0
  for pkg in "$dir"/*.mpk; do
    [ -f "$pkg" ] || continue
    found=1
    name=${pkg##*/}
    id=${name%.mpk}
    before=fresh
    installed "$id" && before=upgrade
    out=$("$PS" --ensure "$pkg" 2>&1) || { echo "plugin=$name refused=$out"; return 1; }
    case "$out" in
      *'"changed":false'*) echo "unchanged" > "$dir/$name.state" ;;
      *'"ok":true'*) echo "$before" > "$dir/$name.state" ;;
      *) echo "plugin=$name refused=$out"; return 1 ;;
    esac
    echo "plugin=$name $out"
  done
  [ "$found" = 1 ] || { echo "error=no plugin packages in $dir"; return 1; }
  return 0
}

retire_webos() {
  pidfile=${CODEX_WEBOS_PIDFILE:-/var/run/codex-webos-service.pid}
  # The service loop first, so nothing respawns the daemon; then the daemon.
  if [ -f "$pidfile" ]; then
    _p=$(cat "$pidfile" 2>/dev/null)
    case "$_p" in *[!0-9]*|"") ;; *) kill "$_p" 2>/dev/null ;; esac
  fi
  killall codex_webos 2>/dev/null
  rm -f "$CODEX_DIR/bin/codex_webos" "$CODEX_DIR/webos_service.sh"
  echo "retired=codex_webos"
}

retire_androidtv() {
  pidfile=${CODEX_ANDROIDTV_PIDFILE:-/var/run/codex-androidtv-service.pid}
  if [ -f "$pidfile" ]; then
    _p=$(cat "$pidfile" 2>/dev/null)
    case "$_p" in *[!0-9]*|"") ;; *) kill "$_p" 2>/dev/null ;; esac
  fi
  killall codex_androidtv 2>/dev/null
  rm -f "$CODEX_DIR/bin/codex_androidtv" "$CODEX_DIR/androidtv_service.sh"
  echo "retired=codex_androidtv"
}

retire() {
  [ -x "$PS" ] || { echo "error=plugin-service is not installed"; return 1; }
  if installed com.melodious.webos; then
    retire_webos
  else
    echo "kept=codex_webos (the webOS plugin is not installed)"
  fi
  if installed com.melodious.androidtv; then
    retire_androidtv
  else
    echo "kept=codex_androidtv (the Android TV plugin is not installed)"
  fi
  # Bind the compatibility ports now that nothing else holds them.
  "$PS" --reload >/dev/null 2>&1
  return 0
}

undo() {
  dir=$1
  [ -x "$PS" ] && [ -d "$dir" ] || return 0
  for st in "$dir"/*.mpk.state; do
    [ -f "$st" ] || continue
    name=${st##*/}
    id=${name%.mpk.state}
    case "$(cat "$st")" in
      fresh) "$PS" --remove "$id" >/dev/null 2>&1 ;;
      upgrade) "$PS" --rollback "$id" >/dev/null 2>&1 ;;
    esac
  done
  return 0
}

case "${1:-}" in
  ensure) ensure "${2:-}" ;;
  retire) retire ;;
  undo) undo "${2:-}" ;;
  *) echo "usage: $0 ensure <dir> | retire | undo <dir>" >&2; exit 2 ;;
esac
