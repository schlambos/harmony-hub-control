#!/bin/sh
# Keep codex_androidtv running: network control for Android and Google TVs
# (docs/ANDROID_TV.md). One copy only; the daemon is restarted 5 s after it
# exits, so an update only has to kill it.
#
# It runs only on a hub that uses it (docs/ARCHITECTURE.md, "What runs while
# the hub is idle"): this shell and the daemon are about 650 kB of RAM, which
# a 32 MB hub with no such TV needs back.
#   androidtv_service.sh         init.sh at boot, and the installers: starts
#                                only when the setup has an Android/Google TV,
#                                and stops a running copy when it has none
#   androidtv_service.sh start   codex_webui, the moment the web app adds,
#                                pairs or looks for one: starts regardless
#   androidtv_service.sh needed  exit 0 when the setup has one
[ -f /etc/melodious-off ] && exit 0
PATH=/data/codex/bin:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin
PID_FILE=/var/run/codex-androidtv-service.pid

# A paired TV, or a device on the hub that is one. DeviceList.json is a single
# long line: tr splits it so grep never holds the whole file.
needed() {
  [ -s /data/codex/androidtv/tvs.tsv ] && return 0
  [ -f /data/resources/DeviceList.json ] || return 1
  tr ',' '\n' < /data/resources/DeviceList.json | grep 'melodious-androidtv-' >/dev/null 2>&1
}

# The service a release before this one left running on a hub with no such
# TV: an update that doesn't restart the hub stops it here. Only a process
# that really is this script is killed (a pid file can outlive its owner), and
# with KILL: the older script's TERM trap went back to its loop.
stop_unneeded() {
  OLD=$(cat "$PID_FILE" 2>/dev/null)
  case "$OLD" in
    *[!0-9]*|"") return 0 ;;
  esac
  if tr '\000' ' ' 2>/dev/null < "/proc/$OLD/cmdline" | grep 'androidtv_service.sh' >/dev/null 2>&1; then
    kill -9 "$OLD" 2>/dev/null
    killall codex_androidtv 2>/dev/null
  fi
  rm -f "$PID_FILE"
}

case "$1" in
  needed) needed; exit $? ;;
  start) ;;
  *) needed || { stop_unneeded; exit 0; } ;;
esac

if [ -f "$PID_FILE" ]; then
  OLD=$(cat "$PID_FILE" 2>/dev/null)
  case "$OLD" in
    *[!0-9]*|"") ;;
    *) if kill -0 "$OLD" 2>/dev/null; then exit 0; fi ;;
  esac
fi
echo $$ > "$PID_FILE"
trap 'rm -f "$PID_FILE"' 0 1 2 15

while [ ! -f /etc/melodious-off ]; do
  if [ -x /data/codex/bin/codex_androidtv ]; then
    # Its log lives in RAM and keeps itself under 64 KB.
    /data/codex/bin/codex_androidtv --dir /data/codex/androidtv --log /var/volatile/codex-androidtv.log
    [ -f /etc/melodious-off ] && break
    sleep 5
  else
    sleep 60
  fi
done
