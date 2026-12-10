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

is_k6() { case "$(uname -r 2>/dev/null)" in 6.*) return 0 ;; *) return 1 ;; esac; }
is_k6 || exit 0
grep -q '^ENABLED=1$' /data/codex/usb_ble_dongle.conf 2>/dev/null || exit 0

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
      --bonds /data/codex/ble/bonds.tsv >> /var/volatile/codex-ble.log 2>&1
    [ -f /etc/melodious-off ] && break
    sleep 5
  else
    sleep 60
  fi
done
