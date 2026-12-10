#!/bin/sh
PATH=/data/codex/bin:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin
# RAM, capped, one rotation: on 6.18 every /cache write lands on mtd4, and an
# uncapped log there eventually fills the partition the hub boots from. The
# flash breadcrumb (codex_breadcrumb.sh) keeps what has to survive a reboot.
LOG=/var/volatile/codex-recovery.log
LOG_MAX_BYTES=32768
SSID_PREFIX=Harmony-Recovery
AP_IF=ath1
AP_IP=192.168.76.1

# Keep the log at 32 KB plus one rotation. The recovery AP is the one path a
# hub with no network takes, so its log was the only uncapped one Melodious
# ever wrote to flash.
rotate_log() {
  [ -f "$LOG" ] || return 0
  # wc may pad the count with spaces; word splitting drops them.
  _n=$(wc -c < "$LOG" 2>/dev/null) || return 0
  set -- $_n
  case "$1" in ''|*[!0-9]*) return 0 ;; esac
  [ "$1" -gt "$LOG_MAX_BYTES" ] || return 0
  rm -f "$LOG.1"
  mv "$LOG" "$LOG.1"
}

log() {
  rotate_log
  echo "$(date) $*" >> "$LOG"
}

ssid() {
  mac=$(cat /sys/class/net/wifi0/address 2>/dev/null | tr -d ':' | cut -c7-12)
  [ -n "$mac" ] || mac=$(cat /sys/class/net/ath0/address 2>/dev/null | tr -d ':' | cut -c7-12)
  [ -n "$mac" ] || mac=hub
  echo "${SSID_PREFIX}-${mac}"
}

# Linux 6.18 replaces the stock MadWifi wifi0/ath1 interfaces with one
# nl80211 ath0. Its wpa_supplicant is built with AP support (kernel6 build).
nl80211_ap() {
  [ ! -e /sys/class/net/wifi0 ] && [ -e /sys/class/net/ath0/phy80211 ]
}

stop_station() {
  killall netmonitor 2>/dev/null
  killall wpa_supplicant 2>/dev/null
  killall udhcpc 2>/dev/null
  ifconfig ath0 down 2>/dev/null
  wlanconfig ath0 destroy 2>/dev/null
  return 0
}

start_nl80211_ap() {
  AP_IF=ath0
  [ -e /sys/class/net/ath9 ] && AP_IF=ath9
  conf=/var/run/codex-recovery-ap.conf
  pid=/var/run/codex-wpa-ap.pid
  {
    echo 'ctrl_interface=/var/run/codex_wpa_ap'
    echo 'network={'
    echo "  ssid=\"$(ssid)\""
    echo '  mode=2'
    echo '  frequency=2437'
    echo '  key_mgmt=NONE'
    echo '}'
  } > "$conf"
  ifconfig "$AP_IF" up >> "$LOG" 2>&1 || return 1
  /usr/sbin/wpa_supplicant -B -P "$pid" -Dnl80211 -i"$AP_IF" -c "$conf" >> "$LOG" 2>&1 || return 1
  ifconfig "$AP_IF" "$AP_IP" netmask 255.255.255.0 up >> "$LOG" 2>&1 || return 1
}

start_ap() {
  if [ -f /var/run/codex-recovery-ap.pid ]; then
    old=$(cat /var/run/codex-recovery-ap.pid 2>/dev/null)
    if [ -n "$old" ] && kill -0 "$old" 2>/dev/null; then
      log "recovery ap already running"
      return 0
    fi
  fi

  rotate_log
  log "starting recovery ap"
  stop_station
  if nl80211_ap; then
    start_nl80211_ap || { log "nl80211 recovery ap failed"; return 1; }
  else
    wlanconfig "$AP_IF" destroy 2>/dev/null
    wlanconfig "$AP_IF" create wlandev wifi0 wlanmode ap >> "$LOG" 2>&1
    iwpriv "$AP_IF" mode 11ng >> "$LOG" 2>&1
    iwconfig "$AP_IF" essid "$(ssid)" channel 6 >> "$LOG" 2>&1
    ifconfig "$AP_IF" "$AP_IP" netmask 255.255.255.0 up >> "$LOG" 2>&1
  fi

  killall codex_dhcpd 2>/dev/null
  killall codex_portal 2>/dev/null
  /data/codex/bin/codex_dhcpd "$AP_IF" "$AP_IP" 192.168.76.100 192.168.76.150 >> "$LOG" 2>&1 &
  /data/codex/bin/codex_portal 80 "$AP_IP" >> "$LOG" 2>&1 &
  echo $! > /var/run/codex-recovery-ap.pid
  echo 3 > /sys/class/input/input0/led 2>/dev/null || :
}

pressed() {
  # 6.18's Pimento driver exposes the physical button directly; stock
  # kernels expose only tde. Prefer the explicit button when present.
  if [ -r /sys/class/input/input0/button ]; then
    [ "$(cat /sys/class/input/input0/button 2>/dev/null)" = "1" ]
    return
  fi
  val=$(cat /sys/class/input/input0/tde 2>/dev/null)
  case "$val" in
    1*) return 0 ;;
    *) return 1 ;;
  esac
}

monitor() {
  count=0
  while [ ! -f /etc/melodious-off ]; do
    if pressed; then
      count=$(expr "$count" + 1)
    else
      count=0
    fi
    if [ "$count" -ge 5 ]; then
      start_ap
      count=0
      sleep 20
    fi
    sleep 1
  done
}

case "$1" in
  monitor) [ -f /etc/melodious-off ] && exit 0; monitor ;;
  boot-tde) [ -f /etc/melodious-off ] && exit 0; start_ap ;;
  start|"") start_ap ;;
  *) echo "usage: $0 [start|boot-tde|monitor]" ;;
esac
