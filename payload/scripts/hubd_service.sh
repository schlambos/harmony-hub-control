#!/bin/sh
# Keeps codex_hubd running: the broker that owns the hub's long-lived engine
# websocket and its two hal connections (Phase B of
# REVIEW_PERSISTENT_HUB_CONNECTIONS.md).  Started by init.sh only on hubs with
# enough RAM; codex_webui falls back to its in-process client whenever the
# broker's socket is not there, so this script failing is never fatal.
#
# Everything it writes lives in RAM: the socket and the log are under
# /var/volatile, nothing here touches flash.
[ -f /etc/melodious-off ] && exit 0
BIN=/data/codex/bin/codex_hubd
[ -x "$BIN" ] || exit 0
LOG=/var/volatile/codex-hubd.log
LOG_MAX_BYTES=16384

rotate_log() {
  [ -f "$LOG" ] || return 0
  # The stock BusyBox has no wc; ls -l puts the size in field 5.
  _n=$(ls -l "$LOG" 2>/dev/null | awk '{print $5}')
  set -- $_n
  case "$1" in ''|*[!0-9]*) return 0 ;; esac
  [ "$1" -gt "$LOG_MAX_BYTES" ] || return 0
  rm -f "$LOG.1"
  mv "$LOG" "$LOG.1"
}

while [ ! -f /etc/melodious-off ]; do
  rotate_log
  "$BIN" >> "$LOG" 2>&1
  # 1 means another broker already owns the socket, or it could not bind it:
  # do not fight over it.  codex_webui keeps working on its in-process path.
  [ "$?" -eq 1 ] && exit 0
  sleep 1
done
