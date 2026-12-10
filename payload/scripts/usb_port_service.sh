#!/bin/sh
# USB port service for Linux 6.18 (Sprint 2, KERNEL6_SPRINT2_USB_DONGLES_FIXES_PROMPT).
# On stock 2.6.31 this exits at once: USB Ethernet there keeps its own service.
#
# Port policy (/data/codex/usb_port.conf, MODE=auto|device|host, default auto):
#   - every boot starts as gadget: stock usbhid owns the port as 046d:c129, so the
#     Setup Wizard's USB steps work; the recovery serial gadget is never bound here.
#   - auto: if a PC configures the gadget within 15 s, stay gadget for the boot.
#     Otherwise, when a host feature is enabled (USB Ethernet, the 5 GHz dongle or
#     the BLE dongle), switch to host. Supported power setup ONLY: a powered OTG
#     Y-adapter, everything connected before power-on (docs: the hub cannot supply
#     VBUS; hot-plugging a hungry adapter can brown-out the hub).
#   - device/host force the role. A recovery boot never reaches this service.
#
# The dongle drivers live in the dongle set on mtd5 (staged with stage-dongle-set.sh).
# This service mounts that store read-only, loads modules with k6-insmod in load.list
# order, copies the approved firmware to /lib/firmware first, and unmounts. The hub
# boots and networks with the set missing, late, removed or corrupt.
OFF_MARKER=${USBPORT_OFF_MARKER:-/etc/melodious-off}
[ -f "$OFF_MARKER" ] && exit 0
PATH=${USBPORT_PATH:-/data/codex/bin:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin}
LOG=${USBPORT_LOG:-/var/volatile/codex-init.log}
CONF=${USBPORT_CONF:-/data/codex/usb_port.conf}
WIFI_CONF=${USBPORT_WIFI_CONF:-/data/codex/usb_wifi_dongle.conf}
BUILTIN_MAC_FILE=${USBPORT_BUILTIN_MAC_FILE:-/data/codex/builtin_wifi_mac}
NETSYS=${USBPORT_NETSYS:-/sys/class/net}
WPA_CONF=${USBPORT_WPA_CONF:-/etc/wpa_supplicant.conf}
WPA_SUPPLICANT=${USBPORT_WPA_SUPPLICANT:-/usr/sbin/wpa_supplicant}
NETMONITOR=${USBPORT_NETMONITOR:-/usr/bin/netmonitor}
WIFI_WAIT=${USBPORT_WIFI_WAIT:-20}
ASSOC_WAIT=${USBPORT_ASSOC_WAIT:-20}
WATCH_POLL=${USBPORT_WATCH_POLL:-2}
FALLBACK_DEBOUNCE=${USBPORT_FALLBACK_DEBOUNCE:-5}
PROMOTING=${USBPORT_PROMOTING:-/var/run/codex-usb-wifi-promoting}
WATCH_PID=${USBPORT_WATCH_PID:-/var/run/codex-usb-wifi-watch.pid}
ROLE_FILE=${USBPORT_ROLE_FILE:-/sys/bus/platform/devices/1b000000.usb/ci_hdrc.0/role}
STORE=${USBPORT_STORE:-/mnt/k6-dongle}
INSMOD=${USBPORT_INSMOD:-/data/codex/bin/k6-insmod}
STATE=${USBPORT_STATE:-/var/run/codex-usb-port.state}
# the hub's stock BusyBox has no ip applet in PATH; busybox-extra carries it
if [ -n "${USBPORT_IP:-}" ]; then IP="$USBPORT_IP"
elif [ -x /data/codex/bin/busybox-extra ]; then IP="/data/codex/bin/busybox-extra ip"; else IP="ip"; fi

log() { echo "$(date) usb-port: $*" >> "$LOG" 2>/dev/null || true; }
is_k6() { case "$(uname -r 2>/dev/null)" in 6.*) return 0 ;; *) return 1 ;; esac; }
role() { cat "$ROLE_FILE" 2>/dev/null || echo unknown; }

set_role() {
  [ -w "$ROLE_FILE" ] || { log "role file not writable; cannot switch to $1"; return 1; }
  echo "$1" > "$ROLE_FILE" 2>>"$LOG" || { log "role write to $1 failed"; return 1; }
  log "role -> $1"
}

host_feature_enabled() {
  [ "$(cat /data/codex/usb_port.conf 2>/dev/null | sed -n 's/^MODE=//p')" = host ] && return 0
  grep -q '^ENABLED=1$' /data/codex/usb_eth.conf 2>/dev/null && return 0
  grep -q '^ENABLED=1$' "$WIFI_CONF" 2>/dev/null && return 0
  grep -q '^ENABLED=1$' /data/codex/usb_ble_dongle.conf 2>/dev/null && return 0
  return 1
}

ensure_host() {
  is_k6 || return 0
  [ "$(role)" = host ] && return 0
  mode=$(sed -n 's/^MODE=//p' "$CONF" 2>/dev/null)
  case "$mode" in
    device) log "MODE=device; staying gadget"; return 0 ;;
    host) ;;
    *) # auto
      host_feature_enabled || { log "auto: no host feature enabled; staying gadget"; return 0; }
      # a PC talking to the gadget wins the port for this boot
      _t=0
      while [ "$_t" -lt 15 ]; do
        for _s in /sys/class/udc/*/state; do
          [ "$(cat "$_s" 2>/dev/null)" = configured ] && { log "auto: gadget configured by a PC; staying gadget"; return 0; }
        done
        sleep 1; _t=$((_t + 1))
      done
      ;;
  esac
  set_role host || return 1
  # the root hub appears as usb1 once the host role is live
  _t=0
  while [ "$_t" -lt 15 ] && [ ! -e /sys/bus/usb/devices/usb1 ]; do sleep 1; _t=$((_t + 1)); done
  [ -e /sys/bus/usb/devices/usb1 ] && log "host root hub usb1 present" || log "host root hub usb1 not seen"
}

dongle_dir() {
  for _d in "$STORE"/kernel6/dongle/*/; do
    [ -f "${_d}load.list" ] && { echo "${_d%/}"; return 0; }
  done
  return 1
}

mount_store() {
  dongle_dir >/dev/null 2>&1 && return 0
  mkdir -p "$STORE" 2>/dev/null
  mount -t jffs2 -o ro,nodev,nosuid,noexec /dev/mtdblock5 "$STORE" 2>>"$LOG" || { log "dongle store mount failed"; return 1; }
  dongle_dir >/dev/null 2>&1 || { log "no dongle set on mtd5"; umount "$STORE" 2>/dev/null; return 1; }
}

install_firmware() { # $1 = dongle dir: approved blobs (flat fw/), one-time copy-up
  for _pair in "fw/mt7610u.bin mediatek/mt7610u.bin" "fw/rtl8761bu_fw.bin rtl_bt/rtl8761bu_fw.bin" \
               "fw/rtl8761bu_config.bin rtl_bt/rtl8761bu_config.bin" "fw/regulatory.db regulatory.db" "fw/rtw8822b_fw.bin rtw88/rtw8822b_fw.bin" "fw/rtl8822b_fw.bin rtl_bt/rtl8822b_fw.bin" "fw/rtl8822b_config.bin rtl_bt/rtl8822b_config.bin"; do
    _src=${_pair%% *}; _dst=${_pair##* }
    if [ -f "$1/$_src" ] && [ ! -f "/lib/firmware/$_dst" ]; then
      mkdir -p "/lib/firmware/${_dst%/*}" 2>/dev/null
      cp "$1/$_src" "/lib/firmware/$_dst" 2>>"$LOG" && log "firmware installed: $_dst"
    fi
  done
}

loaded() { grep -q "^$1 " /proc/modules 2>/dev/null; }

# load_group eth|storage|wifi|ble: load.list is dependency-ordered; group members and
# their dongle-set dependencies are exactly the modules listed for the group below.
load_group() {
  _group=$1
  is_k6 || return 0
  mount_store || return 1
  _dir=$(dongle_dir) || return 1
  install_firmware "$_dir"
  case "$_group" in
    eth)     _want="usbnet mii libphy phylink r8152 asix ax88179_178a cdc_ether cdc_ncm" ;;
    storage) _want="scsi_mod sd_mod usb_storage fat vfat ext4 jbd2 mbcache nls_base nls_cp437 nls_iso8859_1 crc16" ;;
    wifi)    _want="mt76 mt76_usb mt76x02_lib mt76x02_usb mt76x0_common mt76x0u mt76x2_common mt76x2u rtw88_core rtw88_usb rtw88_8822b rtw88_8822bu" ;;
    ble)     _want="btusb" ;;
    *) log "unknown group $_group"; return 1 ;;
  esac
  ensure_host || return 1
  if [ "$_group" = ble ] && [ ! -e /sys/class/bluetooth/hci0 ]; then
    log "ble: hci0 not up yet; refusing to load btusb (it must never claim hci0)"
    return 1
  fi
  # expand the group to its dependency closure (dongle.dep: "mod.ko: dep.ko ...")
  if [ -f "$_dir/dongle.dep" ]; then
    _again=1
    while [ "$_again" = 1 ]; do
      _again=0
      while read -r _mod _deps; do
        _mname=$(echo "${_mod%:}" | sed 's/\.ko$//' | tr '-' '_')
        case " $_want " in *" $_mname "*) ;; *) continue ;; esac
        for _d in $_deps; do
          _dname=$(echo "$_d" | sed 's/\.ko$//' | tr '-' '_')
          case " $_want " in *" $_dname "*) ;; *) _want="$_want $_dname"; _again=1 ;; esac
        done
      done < "$_dir/dongle.dep"
    done
  fi
  while read -r _m; do
    _name=${_m%.ko}
    _mod=$(echo "$_name" | tr '-' '_')
    case " $_want " in *" $_mod "*) ;; *) continue ;; esac
    loaded "$_mod" && continue
    "$INSMOD" "$_dir/$_m" >> "$LOG" 2>&1 && log "loaded $_m" || log "load failed: $_m"
  done < "$_dir/load.list"
  umount "$STORE" 2>/dev/null || true
}

storage_mount() { # strictly optional sink: logs/backups/crash records; never executed from
  load_group storage || return 1
  _t=0
  while [ "$_t" -lt 10 ]; do
    for _d in /dev/sd?1; do
      [ -b "$_d" ] || continue
      mkdir -p /mnt/usb-storage
      if mount -t vfat -o noexec,nosuid,nodev,flush "$_d" /mnt/usb-storage 2>>"$LOG" ||
         mount -t ext4 -o noexec,nosuid,nodev "$_d" /mnt/usb-storage 2>>"$LOG"; then
        log "USB storage mounted at /mnt/usb-storage ($_d, noexec)"
        echo "mounted $_d" > "$STATE.storage" 2>/dev/null || true
        return 0
      fi
    done
    sleep 1; _t=$((_t + 1))
  done
  log "no USB storage partition found"
  return 1
}

# --- 5 GHz USB Wi-Fi (docs/USB_5GHZ_WIFI.md): Option A naming -------------
# ath0 is always the primary client. Dongle present+healthy: dongle is ath0,
# built-in is ath9 (standby + recovery AP). Anything fails: built-in is ath0,
# byte-for-byte the stock behaviour. Unplugging the dongle is the manual
# fallback; wifi_watchdog automates the same rename.
wifi_conf_value() { awk -v k="$1" 'index($0, k "=") == 1 { print substr($0, length(k) + 2); exit }' "$WIFI_CONF" 2>/dev/null; }
wifi_enabled() { [ "$(wifi_conf_value ENABLED)" = 1 ]; }
wifi_country() {
  _c=$(wifi_conf_value COUNTRY)
  case "$_c" in [ABCDEFGHIJKLMNOPQRSTUVWXYZ][ABCDEFGHIJKLMNOPQRSTUVWXYZ]) echo "$_c" ;; *) echo "" ;; esac
}

# The built-in radio's MAC is the hub's identity (BT, hub client id, recovery
# SSID): ath9 when promoted, else the saved MAC, else ath0 (built-in there).
builtin_mac() {
  for _f in "$NETSYS/ath9/address" "$BUILTIN_MAC_FILE" "$NETSYS/ath0/address"; do
    _m=$(cat "$_f" 2>/dev/null)
    case "$_m" in ??:??:??:??:??:??) echo "$_m"; return 0 ;; esac
  done
  return 1
}

save_builtin_mac() { # $1 = MAC of the built-in radio (ath0 before any rename)
  [ -n "$1" ] || return 0
  _old=$(cat "$BUILTIN_MAC_FILE" 2>/dev/null)
  [ "$_old" = "$1" ] && return 0
  mkdir -p "$(dirname "$BUILTIN_MAC_FILE")" 2>/dev/null
  echo "$1" > "$BUILTIN_MAC_FILE" 2>/dev/null && log "wifi: saved built-in MAC $1"
}

wifi_radio() { [ -e "$NETSYS/ath9" ] && echo usb || echo builtin; }
wifi_driver() {
  _d=$(readlink "$NETSYS/ath0/device/driver" 2>/dev/null)
  echo "${_d##*/}"
}
wifi_chip() {
  case "$(wifi_driver)" in
    mt76x0u) echo MT7610U ;;
    mt76x2u) echo MT7612U ;;
    rtw88_8822bu|rtw88-8822bu) echo RTL8822BU ;;
    *) wifi_driver ;;
  esac
}
wifi_status_lines() {
  echo "wifi_radio=$(wifi_radio)"
  echo "wifi_driver=$(wifi_driver)"
  echo "wifi_chip=$(wifi_chip)"
  echo "usb_wifi_enabled=$(wifi_enabled && echo 1 || echo 0)"
  echo "usb_wifi_country=$(wifi_country)"
  echo "usb_wifi_supported=$(is_k6 && echo 1 || echo 0)"
  echo "wifi_builtin_mac=$(builtin_mac)"
}

# Any wlan* that is not the built-in radio. The built-in is ath0 by then
# (renamed by /init on 6.18); belt-and-braces: skip ath9k-driven interfaces
# and the interface carrying the saved built-in MAC.
find_dongle_iface() {
  _saved=$(cat "$BUILTIN_MAC_FILE" 2>/dev/null)
  for _d in "$NETSYS"/wlan*; do
    [ -e "$_d" ] || continue
    _drv=$(readlink "$_d/device/driver" 2>/dev/null)
    case "${_drv##*/}" in ath9k|ath9k_htc) continue ;; esac
    _m=$(cat "$_d/address" 2>/dev/null)
    [ -n "$_saved" ] && [ "$_m" = "$_saved" ] && continue
    echo "${_d##*/}"
    return 0
  done
  return 1
}

ensure_netmonitor() {
  pidof netmonitor >/dev/null 2>&1 && return 0
  [ -x "$NETMONITOR" ] || return 0
  "$NETMONITOR" >> "$LOG" 2>&1 &
  log "wifi: netmonitor (re)started"
}

start_supplicant() { "$WPA_SUPPLICANT" -s -iath0 -c "$WPA_CONF" >> "$LOG" 2>&1 & }

assoc_ok() { # bounded wait for wpa_state=COMPLETED when wpa_cli exists
  command -v wpa_cli >/dev/null 2>&1 || return 0
  _t=0
  while [ "$_t" -lt "$ASSOC_WAIT" ]; do
    wpa_cli -i ath0 status 2>/dev/null | grep -q '^wpa_state=COMPLETED' && return 0
    sleep 1; _t=$((_t + 1))
  done
  return 1
}

# Client on ath0 after a rename: supplicant, association, DHCP. $1 = gate:
# when 1, association/DHCP failure is an error (promotion); when 0 it is
# only logged (fallback is the last resort and stays up regardless).
start_client() {
  start_supplicant
  sleep 1
  if [ "$1" = 1 ]; then
    assoc_ok || { log "wifi: ath0 did not associate within ${ASSOC_WAIT}s"; return 1; }
    udhcpc -i ath0 -n -q >> "$LOG" 2>&1 || { log "wifi: DHCP on ath0 failed"; return 1; }
  else
    udhcpc -i ath0 -n -q >> "$LOG" 2>&1 || log "wifi: DHCP on ath0 failed (supplicant keeps retrying)"
  fi
  ensure_netmonitor
}

wifi_write_state() { # RAM only: what the overview/API reports
  { echo "wifi_radio=$(wifi_radio)"; echo "wifi_driver=$(wifi_driver)"; } > "$STATE.wifi" 2>/dev/null || true
}

# Undo a promotion: park the dongle back under its old name ($1, may be
# empty), built-in ath9 -> ath0, client restarted on the built-in.
wifi_rollback() {
  log "wifi: falling back to the built-in radio as ath0"
  rm -f "$PROMOTING" 2>/dev/null
  killall wpa_supplicant 2>/dev/null; killall udhcpc 2>/dev/null; sleep 1
  ifconfig ath0 down 2>/dev/null
  [ -n "$1" ] && $IP link set ath0 name "$1" 2>>"$LOG"
  if [ -e "$NETSYS/ath9" ]; then
    ifconfig ath9 down 2>/dev/null
    $IP link set ath9 name ath0 2>>"$LOG" || { log "wifi: rename ath9->ath0 failed"; return 1; }
  fi
  ifconfig ath0 up 2>/dev/null
  start_client 0
  wifi_write_state
}

wifi_promote() { # promotion only (no module loading): QEMU + tests drive this
  [ -e "$NETSYS/ath9" ] && { log "wifi: dongle already primary (ath9 present)"; return 0; }
  _t=0; _dongle=""
  while [ "$_t" -lt "$WIFI_WAIT" ]; do
    _dongle=$(find_dongle_iface) && break
    sleep 1; _t=$((_t + 1))
  done
  if [ -z "$_dongle" ]; then
    log "wifi: no dongle interface within ${WIFI_WAIT}s; built-in stays ath0"
    pidof wpa_supplicant >/dev/null 2>&1 || start_client 0
    return 1
  fi
  [ -e "$NETSYS/ath0" ] || { log "wifi: no built-in ath0 to stand by; not promoting $_dongle"; return 1; }
  echo $$ > "$PROMOTING" 2>/dev/null
  save_builtin_mac "$(cat "$NETSYS/ath0/address" 2>/dev/null)"
  log "wifi: promoting dongle $_dongle to ath0; built-in becomes ath9"
  killall wpa_supplicant 2>/dev/null; killall udhcpc 2>/dev/null; sleep 1
  ifconfig ath0 down 2>/dev/null; ifconfig "$_dongle" down 2>/dev/null; sleep 1
  if ! $IP link set ath0 name ath9 2>>"$LOG"; then
    log "wifi: rename ath0->ath9 failed; restoring client on built-in"
    ifconfig ath0 up 2>/dev/null; start_supplicant; rm -f "$PROMOTING"; return 1
  fi
  sleep 1
  _t=0
  while [ "$_t" -lt 5 ] && ! $IP link set "$_dongle" name ath0 2>>"$LOG"; do sleep 1; _t=$((_t + 1)); done
  if [ "$_t" -ge 5 ]; then
    log "wifi: rename $_dongle->ath0 failed; rolling back"
    wifi_rollback ""; return 1
  fi
  ifconfig ath9 up 2>/dev/null; ifconfig ath0 up 2>/dev/null
  rm -f "$PROMOTING" 2>/dev/null
  if ! start_client 1; then
    wifi_rollback "$_dongle"; return 1
  fi
  wifi_write_state
  log "wifi: dongle is ath0; built-in standby is ath9"
}

wifi_dongle_start() { # Option A: load the drivers, then promote
  load_group wifi || return 1
  wifi_promote
}

# One fallback pass: ath0 gone while ath9 exists = dongle unplugged or a
# USB error. Debounced and promotion-aware so a rename in flight (ath0
# briefly absent by design) never triggers it.
wifi_fallback_once() {
  [ -e "$NETSYS/ath9" ] || return 0
  [ -e "$NETSYS/ath0" ] && { ensure_netmonitor; return 0; }
  [ -e "$PROMOTING" ] && return 0
  [ "$FALLBACK_DEBOUNCE" -gt 0 ] && sleep "$FALLBACK_DEBOUNCE"
  { [ -e "$NETSYS/ath9" ] && [ ! -e "$NETSYS/ath0" ] && [ ! -e "$PROMOTING" ]; } || return 0
  log "wifi: ath0 disappeared with ath9 present; dongle unplugged or USB error"
  killall wpa_supplicant 2>/dev/null; killall udhcpc 2>/dev/null; sleep 1
  ifconfig ath9 down 2>/dev/null
  $IP link set ath9 name ath0 2>>"$LOG" || { log "wifi: fallback rename ath9->ath0 failed"; return 1; }
  ifconfig ath0 up 2>/dev/null
  start_client 0
  wifi_write_state
  log "wifi: built-in radio is ath0 again (unplug fallback)"
}

# Light watchdog: RAM state/log only, no flash writes per tick.
wifi_watchdog() {
  if [ -f "$WATCH_PID" ] && kill -0 "$(cat "$WATCH_PID" 2>/dev/null)" 2>/dev/null; then
    log "wifi: fallback watchdog already running"
    return 0
  fi
  echo $$ > "$WATCH_PID" 2>/dev/null
  log "wifi: fallback watchdog started (poll ${WATCH_POLL}s)"
  while [ ! -f "$OFF_MARKER" ] && wifi_enabled; do
    wifi_fallback_once
    sleep "$WATCH_POLL"
  done
  rm -f "$WATCH_PID" 2>/dev/null
  log "wifi: fallback watchdog stopped"
}

eth_start() { # 6.18 bring-up: host role + drivers + DHCP. Wi-Fi is never switched off
  # here: the wired route is preferred by metric while ath0 stays associated as the
  # safety net, exactly the invariant usb_eth_service.sh keeps on stock.
  load_group eth || return 1
  _t=0; _if=""
  while [ "$_t" -lt 20 ]; do
    for _i in /sys/class/net/eth* /sys/class/net/en*; do
      [ -e "$_i" ] || continue
      case "$_i" in */eth0|*/en*) _if=${_i##*/} ;; esac
    done
    [ -n "$_if" ] && break
    sleep 1; _t=$((_t + 1))
  done
  [ -n "$_if" ] || { log "eth: no wired interface appeared"; return 1; }
  ifconfig "$_if" up 2>>"$LOG"
  udhcpc -i "$_if" -n -q 2>>"$LOG" && log "eth: $_if has DHCP lease; wired preferred, Wi-Fi kept as safety net"     || { log "eth: DHCP on $_if failed; Wi-Fi remains primary"; return 1; }
  echo "eth $_if" > "$STATE.eth" 2>/dev/null || true
}

ble_dongle_start() { # kernel side only: hci1 up, hci0 (hal's CSR8811) untouched
  _t=0
  while [ "$_t" -lt 30 ] && [ ! -e /sys/class/bluetooth/hci0 ]; do sleep 1; _t=$((_t + 1)); done
  load_group ble || return 1
  _t=0
  while [ "$_t" -lt 15 ] && [ ! -e /sys/class/bluetooth/hci1 ]; do sleep 1; _t=$((_t + 1)); done
  if [ -e /sys/class/bluetooth/hci1 ]; then
    hciconfig hci1 down 2>/dev/null || true   # keep bluetoothd 4.101 off it; the NimBLE daemon (later sprint) owns hci1
    log "ble: dongle present as hci1 (kept down for the future codex_ble); hci0 unaffected"
    echo "hci1 present" > "$STATE.ble" 2>/dev/null || true
  else
    log "ble: no hci1 appeared (dongle absent or firmware refused)"
    return 1
  fi
}

case "${1:-status}" in
  ensure-host) ensure_host ;;
  load) load_group "${2:-}" ;;
  eth) eth_start ;;
  storage) storage_mount ;;
  wifi) wifi_dongle_start ;;
  wifi-promote) wifi_promote ;;
  wifi-fallback) wifi_fallback_once ;;
  wifi-watchdog) wifi_watchdog ;;
  wifi-status) wifi_status_lines ;;
  ble) ble_dongle_start ;;
  role) role ;;
  status) echo "role=$(role)"; wifi_status_lines; dongle_dir 2>/dev/null || echo "dongle set: none mounted/found" ;;
  *) echo "usage: $0 ensure-host|load eth|storage|wifi|wifi-promote|wifi-fallback|wifi-watchdog|wifi-status|ble|role|status" >&2; exit 2 ;;
esac
