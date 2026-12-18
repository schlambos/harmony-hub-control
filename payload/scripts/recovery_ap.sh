#!/bin/sh
PATH=${RECOVERY_PATH:-/data/codex/bin:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin}
# RAM, capped, one rotation: on 6.18 every /cache write lands on mtd4, and an
# uncapped log there eventually fills the partition the hub boots from. The
# flash breadcrumb (codex_breadcrumb.sh) keeps what has to survive a reboot.
LOG=${RECOVERY_LOG:-/var/volatile/codex-recovery.log}
LOG_MAX_BYTES=${RECOVERY_LOG_MAX_BYTES:-32768}
SSID_PREFIX=Harmony-Recovery
AP_IF=ath1
# Test/off-hub overrides (production defaults unchanged): fake sysfs root and
# the saved built-in MAC written by usb_port_service.sh at dongle promotion.
SYS_NET=${RECOVERY_SYS_NET:-/sys/class/net}
BUILTIN_MAC_FILE=${RECOVERY_BUILTIN_MAC_FILE:-/data/codex/builtin_wifi_mac}
AP_IP=192.168.76.1

# Keep the log at 32 KB plus one rotation. The recovery AP is the one path a
# hub with no network takes, so its log was the only uncapped one Melodious
# ever wrote to flash.
rotate_log() {
  [ -f "$LOG" ] || return 0
  _n=$(wc -c < "$LOG" 2>/dev/null | tr -d "[:space:]")
  case "$_n" in ''|*[!0-9]*) return 0 ;; esac
  [ "$_n" -gt "$LOG_MAX_BYTES" ] || return 0
  rm -f "$LOG.1"
  mv "$LOG" "$LOG.1"
}

log() {
  rotate_log
  echo "$(date) $*" >> "$LOG"
}

ssid() {
  # The suffix is the BUILT-IN radio's MAC, so the recovery SSID never changes
  # when a USB dongle is promoted to ath0: stock wifi0 parent first, then the
  # standby ath9, then the saved built-in MAC, then ath0 (built-in when no
  # dongle is primary).
  mac=$(cat "$SYS_NET/wifi0/address" 2>/dev/null | tr -d ':' | cut -c7-12)
  [ -n "$mac" ] || mac=$(cat "$SYS_NET/ath9/address" 2>/dev/null | tr -d ':' | cut -c7-12)
  [ -n "$mac" ] || mac=$(tr -d ':' < "$BUILTIN_MAC_FILE" 2>/dev/null | cut -c7-12)
  [ -n "$mac" ] || mac=$(cat "$SYS_NET/ath0/address" 2>/dev/null | tr -d ':' | cut -c7-12)
  [ -n "$mac" ] || mac=hub
  echo "${SSID_PREFIX}-${mac}"
}

# Linux 6.18 replaces the stock MadWifi wifi0/ath1 interfaces with one
# nl80211 ath0. Its wpa_supplicant is built with AP support (kernel6 build).
nl80211_ap() {
  [ ! -e "$SYS_NET/wifi0" ] && { [ -e "$SYS_NET/ath0/phy80211" ] || [ -e "$SYS_NET/ath9/phy80211" ]; }
}

stop_station() {
  # Two radios (6.18 + USB dongle primary): the recovery AP runs on the
  # built-in ath9 and the dongle client on ath0 keeps running beside it.
  if nl80211_ap && [ -e "$SYS_NET/ath9" ]; then
    ifconfig ath9 down 2>/dev/null
    return 0
  fi
  killall netmonitor 2>/dev/null
  killall wpa_supplicant 2>/dev/null
  killall udhcpc 2>/dev/null
  ifconfig ath0 down 2>/dev/null
  wlanconfig ath0 destroy 2>/dev/null
  return 0
}

start_nl80211_ap() {
  # Always the built-in radio: ath9 when a dongle holds ath0, else ath0.
  AP_IF=ath0
  [ -e "$SYS_NET/ath9" ] && AP_IF=ath9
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
  ${RECOVERY_WPA_SUPPLICANT:-/usr/sbin/wpa_supplicant} -B -P "$pid" -Dnl80211 -i"$AP_IF" -c "$conf" >> "$LOG" 2>&1 || return 1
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

# codex_webui supervision: the web server is the hub's whole interface, and
# nothing restarted it if it died (killed for memory on a 32 MB hub, or any
# other exit) until someone power-cycled the hub. This monitor is awake
# every second anyway, so its loop checks the web server too: no new
# resident process, and the always-on RSS in tools/ci/check_idle_budget.py
# does not grow. A check every WEBUI_CHECK_TICKS passes (about five
# seconds) puts a dead server back well inside 30 seconds.
#
# It must never fight an update or a turn-off:
#   * Melodious off (/etc/melodious-off, or the legacy marker): the monitor
#     loop itself exits, and webui_tick checks both markers again before
#     it starts anything.
#   * An update: the three installers (install_webui.py, install_webui.ps1,
#     desktop/src/hub-update/hub_update.sh) stop codex_webui on purpose to
#     free its file before replacing it, then start the new copy
#     themselves. Before the first file can be stopped they write
#     /var/run/codex-webui-hold with an expiry (uptime + 900 seconds), and
#     their restart step writes it again before it kills the server and
#     removes it once the new copy is started. While the hold is there
#     webui_tick does nothing and counts no attempt, so the old copy can
#     never come back mid-update. A hold past its expiry is stale (an
#     installer that died mid-update) and is removed, so supervision
#     resumes on its own; a hold with no readable expiry stands aside
#     until it is removed or the hub restarts (the file is in RAM).
#
# It can't loop: restarts in a row back off (10, 20, 40, 80 seconds
# between tries), and after WEBUI_MAX_ATTEMPTS restarts that never stayed
# up it stops, with one line in this log. Staying up for
# WEBUI_STABLE_SECONDS, or a reboot (the state is in RAM), clears the
# count, so a later unrelated death gets a fresh set of tries. The state
# is one small RAM file, so a monitor that itself restarts keeps the count.
WEBUI_BIN=${RECOVERY_WEBUI_BIN:-/data/codex/bin/codex_webui}
WEBUI_LOG=${RECOVERY_WEBUI_LOG:-/var/volatile/codex-init.log}
WEBUI_HOLD=${RECOVERY_WEBUI_HOLD:-/var/run/codex-webui-hold}
WEBUI_STATE=${RECOVERY_WEBUI_STATE:-/var/run/codex-webui-restarts}
MELODIOUS_OFF=${RECOVERY_MELODIOUS_OFF:-/etc/melodious-off}
MELODIOUS_OFF_LEGACY=${RECOVERY_MELODIOUS_OFF_LEGACY:-/data/codex/melodious-off}
WEBUI_UPTIME=${RECOVERY_UPTIME:-/proc/uptime}
WEBUI_CHECK_TICKS=${RECOVERY_WEBUI_CHECK_TICKS:-5}
WEBUI_MAX_ATTEMPTS=${RECOVERY_WEBUI_MAX_ATTEMPTS:-5}
WEBUI_STABLE_SECONDS=${RECOVERY_WEBUI_STABLE_SECONDS:-60}

webui_now() {
  _now=$(awk '{ print int($1) }' "$WEBUI_UPTIME" 2>/dev/null)
  case "$_now" in ''|*[!0-9]*) _now=0 ;; esac
  echo "$_now"
}

webui_running() {
  ps 2>/dev/null | grep '[c]odex_webui' >/dev/null 2>&1
}

# The installers' stand-aside hold: present and not past its expiry.
webui_held() {
  [ -f "$WEBUI_HOLD" ] || return 1
  _deadline=$(sed -n '1p' "$WEBUI_HOLD" 2>/dev/null)
  case "$_deadline" in ''|*[!0-9]*) return 0 ;; esac
  _now=$(webui_now)
  [ "$_now" = 0 ] && return 0
  [ "$_now" -le "$_deadline" ] && return 0
  rm -f "$WEBUI_HOLD"
  return 1
}

# One supervision pass. The monitor loop calls it every WEBUI_CHECK_TICKS
# passes; "webui-tick" runs one pass for tests and for hand checks.
webui_tick() {
  [ -f "$MELODIOUS_OFF" ] && return 0
  [ -f "$MELODIOUS_OFF_LEGACY" ] && return 0
  webui_held && return 0
  [ -x "$WEBUI_BIN" ] || return 0
  _now=$(webui_now)
  # State: attempts, next-due uptime, last-start uptime, gave-up flag.
  set -- $(cat "$WEBUI_STATE" 2>/dev/null)
  _attempts=${1:-0}
  _due=${2:-0}
  _started=${3:-0}
  _gaveup=${4:-0}
  case "$_attempts$_due$_started$_gaveup" in *[!0-9]*)
    _attempts=0; _due=0; _started=0; _gaveup=0 ;;
  esac
  if webui_running; then
    # Back, and stayed back: a fresh death later is a new incident.
    if [ "$_attempts" -gt 0 ] && [ "$_started" -gt 0 ] &&
       [ "$_now" -ge $((_started + WEBUI_STABLE_SECONDS)) ]; then
      rm -f "$WEBUI_STATE"
    fi
    return 0
  fi
  [ "$_gaveup" = 1 ] && return 0
  if [ "$_attempts" -ge "$WEBUI_MAX_ATTEMPTS" ]; then
    printf '%s %s %s %s\n' "$_attempts" "$_due" "$_started" 1 > "$WEBUI_STATE" 2>/dev/null
    log "codex_webui supervision: gave up after $WEBUI_MAX_ATTEMPTS restarts in a row; not restarting it again until it has stayed up or the hub restarts"
    return 0
  fi
  [ "$_now" -lt "$_due" ] && return 0
  # An installer may have set the hold, or a turn-off landed, since the
  # checks at the top of this pass: look again before starting anything.
  [ -f "$MELODIOUS_OFF" ] && return 0
  [ -f "$MELODIOUS_OFF_LEGACY" ] && return 0
  webui_held && return 0
  webui_running && return 0
  _attempts=$((_attempts + 1))
  # Back off before the next try if this one dies straight away:
  # 10 seconds, doubling per attempt in a row.
  _delay=10
  _i=1
  while [ "$_i" -lt "$_attempts" ]; do
    _delay=$((_delay * 2))
    _i=$((_i + 1))
  done
  printf '%s %s %s %s\n' "$_attempts" $((_now + _delay)) "$_now" 0 > "$WEBUI_STATE" 2>/dev/null
  log "codex_webui not running; restarting it (attempt $_attempts of $WEBUI_MAX_ATTEMPTS)"
  "$WEBUI_BIN" 8080 >> "$WEBUI_LOG" 2>&1 &
}

# The flash breadcrumb's flush, once every BREADCRUMB_TICKS passes of the
# monitor loop below (about five minutes). It used to be a second resident
# shell with its own sleep, about 680 kB of RAM a 32 MB hub idles without
# (docs/ARCHITECTURE.md, "What runs while the hub is idle"). It runs in the
# background so the button is still read every second, and it is the same
# codex_breadcrumb.sh flush as before: the 32 KB cap and its fail-closed rule
# (#575) live there, not here. init.sh starts the breadcrumb's own loop instead
# when this monitor isn't running.
BREADCRUMB_TICKS=300

monitor() {
  count=0
  ticks=0
  webui_ticks=0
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
    ticks=$((ticks + 1))
    if [ "$ticks" -ge "$BREADCRUMB_TICKS" ]; then
      ticks=0
      if [ -x /data/codex/codex_breadcrumb.sh ]; then
        /data/codex/codex_breadcrumb.sh flush >/dev/null 2>&1 &
      fi
    fi
    webui_ticks=$((webui_ticks + 1))
    if [ "$webui_ticks" -ge "$WEBUI_CHECK_TICKS" ]; then
      webui_ticks=0
      webui_tick
    fi
    sleep 1
  done
}

case "$1" in
  ssid) ssid ;;
  monitor) [ -f /etc/melodious-off ] && exit 0; monitor ;;
  boot-tde) [ -f /etc/melodious-off ] && exit 0; start_ap ;;
  webui-tick) webui_tick ;;
  start|"") start_ap ;;
  *) echo "usage: $0 [start|boot-tde|monitor|webui-tick]" ;;
esac
