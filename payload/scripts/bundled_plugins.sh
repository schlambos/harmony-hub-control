#!/bin/sh
# Convert the two legacy network TV integrations to their repository plugins.
#
#   bundled_plugins.sh convert       fetch and --ensure each needed, uninstalled plugin
#   bundled_plugins.sh retire        stop and delete the daemon each installed plugin replaced
#   bundled_plugins.sh needed <id>   exit 0 when the hub's own data shows the integration
#   bundled_plugins.sh legacy <id>   exit 0 when the legacy daemon must keep running
#
# convert tries both plugins and returns nonzero if either needed fetch fails. Update
# callers deliberately continue after that failure: retire checks what is actually
# installed, and init.sh keeps an unconverted legacy daemon running. A later update,
# repository fetch or app upload can finish the conversion without pairing again.
#
# BusyBox 1.13 on the hub: no stat, mktemp or grep -E.
# Like every Melodious script: nothing runs while Melodious is turned off.
if [ -f /etc/melodious-off ]; then
  echo "error=Melodious is turned off on this hub"
  exit 1
fi
PS=${PLUGIN_SERVICE:-/data/codex/bin/plugin-service}
CODEX_DIR=${CODEX_DIR:-/data/codex}
DEVICE_LIST=${DEVICE_LIST:-/data/resources/DeviceList.json}
PLUGIN_STATE_DIR=${PLUGIN_STATE_DIR:-$CODEX_DIR/plugins/state}
PATH=/data/codex/bin:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin
export PATH

installed() {
  [ -x "$PS" ] && "$PS" --list 2>/dev/null | grep "\"id\":\"$1\"" >/dev/null 2>&1
}

state_needed() {
  for f in "$PLUGIN_STATE_DIR/$1"/* "$PLUGIN_STATE_DIR/$1"/vault/*; do
    [ -f "$f" ] && return 0
  done
  return 1
}

needed() {
  case "$1" in
    com.melodious.webos)
      [ -f "$CODEX_DIR/webos/tvs.tsv" ] && return 0
      tag=melodious-webos-
      ;;
    com.melodious.androidtv)
      for f in "$CODEX_DIR"/androidtv/*; do
        [ -f "$f" ] && return 0
      done
      tag=melodious-androidtv-
      ;;
    *) return 1 ;;
  esac
  state_needed "$1" && return 0
  [ -f "$DEVICE_LIST" ] || return 1
  # DeviceList.json is one long line: tr bounds what grep holds in memory.
  tr ',' '\n' < "$DEVICE_LIST" | grep "$tag" >/dev/null 2>&1
}

legacy() {
  installed "$1" && return 1
  needed "$1"
}

convert_one() {
  id=$1
  url=$2
  sha=$3
  size=$4
  if installed "$id"; then
    echo "unchanged=$id"
    return 0
  fi
  if ! needed "$id"; then
    echo "not-needed=$id"
    return 0
  fi
  if [ ! -x "$PS" ]; then
    echo "kept=$id error=plugin-service is not installed"
    return 1
  fi
  out=$("$PS" --fetch "$url" "$sha" "$size" --ensure 2>&1)
  rc=$?
  if [ "$rc" -ne 0 ]; then
    echo "kept=$id refused=$out"
    return 1
  fi
  case "$out" in
    *'"ok":true'*) echo "plugin=$id $out"; return 0 ;;
    *) echo "kept=$id refused=$out"; return 1 ;;
  esac
}

convert() {
  failed=0
  convert_one com.melodious.webos \
    https://github.com/schlambos/melodious-plugins/releases/download/com.melodious.webos-1.0.0/com.melodious.webos.mpk \
    0729039ffbd3ef31e7543ced18e327ce079768b67c42efa30110ab3754a1c6d3 197580 || failed=1
  convert_one com.melodious.androidtv \
    https://github.com/schlambos/melodious-plugins/releases/download/com.melodious.androidtv-1.0.0/com.melodious.androidtv.mpk \
    6e593b5ed069c24d217ac97ee5873715d69c51e4d5f4cb900e1e8795734b3e4d 238601 || failed=1
  return "$failed"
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

case "${1:-}" in
  convert) convert ;;
  retire) retire ;;
  needed) needed "${2:-}" ;;
  legacy) legacy "${2:-}" ;;
  *) echo "usage: $0 convert | retire | needed <id> | legacy <id>" >&2; exit 2 ;;
esac
