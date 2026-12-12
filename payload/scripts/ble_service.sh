#!/bin/sh
# Keep codex_ble running: BLE (NimBLE) on the USB dongle hci1 (W7).
# Started by init.sh only on Linux 6.18 with /data/codex/usb_ble_dongle.conf
# ENABLED=1; exits at once anywhere else, so stock 2.6.31 hubs never see it.
# hci0 (the built-in CSR8811 owned by hal) is never touched: usb_port_service.sh
# loads btusb only after hci0 exists and keeps hci1 down until codex_ble
# claims it with HCI_CHANNEL_USER. One copy only; restarted 5 s after exit.
[ -f /etc/melodious-off ] && exit 0
PATH=/data/codex/bin:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin
PID_FILE=/var/run/codex-ble-service.pid
LOG=/var/volatile/codex-ble.log
LOG_MAX_BYTES=16384

is_k6() { case "$(uname -r 2>/dev/null)" in 6.*) return 0 ;; *) return 1 ;; esac; }
is_k6 || exit 0
grep -q '^ENABLED=1$' /data/codex/usb_ble_dongle.conf 2>/dev/null || exit 0
mkdir -p /data/codex/ble && chmod 700 /data/codex/ble || exit 1

rotate_log() {
  [ -f "$LOG" ] || return 0
  mv -f "$LOG" "$LOG.1"
}

write_log() {
  # Count bytes and rotate even if a noisy daemon stays running.
  LC_ALL=C
  bytes=0
  if [ -f "$LOG" ]; then
    # The stock BusyBox has no wc; ls -l puts the size in field 5.
    size=$(ls -l "$LOG" 2>/dev/null | awk '{print $5}')
    set -- $size
    case "$1" in ''|*[!0-9]*) ;; *) bytes=$1 ;; esac
  fi
  while IFS= read -r line || [ -n "$line" ]; do
    if [ "${#line}" -ge "$LOG_MAX_BYTES" ]; then
      line=$(printf '%.*s' "$((LOG_MAX_BYTES - 1))" "$line")
    fi
    line_bytes=$((${#line} + 1))
    if [ "$((bytes + line_bytes))" -gt "$LOG_MAX_BYTES" ]; then
      rotate_log || continue
      bytes=0
    fi
    if printf '%s\n' "$line" >> "$LOG"; then
      bytes=$((bytes + line_bytes))
    fi
  done
}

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
  if [ -x /data/codex/bin/codex_ble ]; then
    /data/codex/bin/codex_ble --device 1 --port 8098 \
      --bonds /data/codex/ble/bonds.tsv 2>&1 | write_log
    [ -f /etc/melodious-off ] && break
    sleep 5
  else
    sleep 60
  fi
done
