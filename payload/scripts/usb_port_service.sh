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
[ -f /etc/melodious-off ] && exit 0
PATH=/data/codex/bin:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin
LOG=${USBPORT_LOG:-/cache/codex-init.log}
CONF=${USBPORT_CONF:-/data/codex/usb_port.conf}
ROLE_FILE=${USBPORT_ROLE_FILE:-/sys/bus/platform/devices/1b000000.usb/ci_hdrc.0/role}
STORE=${USBPORT_STORE:-/mnt/k6-dongle}
INSMOD=${USBPORT_INSMOD:-/data/codex/bin/k6-insmod}
STATE=${USBPORT_STATE:-/var/run/codex-usb-port.state}
# the hub's stock BusyBox has no ip applet in PATH; busybox-extra carries it
if [ -x /data/codex/bin/busybox-extra ]; then IP="/data/codex/bin/busybox-extra ip"; else IP="ip"; fi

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
  grep -q '^ENABLED=1$' /data/codex/usb_wifi_dongle.conf 2>/dev/null && return 0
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

wifi_dongle_start() { # Option A: the dongle becomes ath0; the built-in radio is ath9 standby
  load_group wifi || return 1
  _t=0
  while [ "$_t" -lt 20 ] && [ ! -e /sys/class/net/wlan1 ] && [ ! -e /sys/class/net/wlan0 ]; do sleep 1; _t=$((_t + 1)); done
  _dongle=""
  for _i in wlan1 wlan0; do [ -e "/sys/class/net/$_i" ] && [ "$_i" != ath0 ] && _dongle=$_i; done
  [ -n "$_dongle" ] || { log "wifi: no dongle interface appeared"; return 1; }
  [ -e /sys/class/net/ath9 ] && { log "wifi: dongle already primary"; return 0; }
  log "wifi: promoting dongle $_dongle to ath0; built-in becomes ath9"
  killall wpa_supplicant 2>/dev/null; killall udhcpc 2>/dev/null
  _t=0; while [ "$_t" -lt 10 ] && grep -q wpa_supplicant /proc/*/comm 2>/dev/null; do sleep 1; _t=$((_t + 1)); done
  sleep 1
  ifconfig ath0 down 2>/dev/null; ifconfig "$_dongle" down 2>/dev/null; sleep 1
  $IP link set ath0 name ath9 2>>"$LOG" || { log "wifi: rename ath0->ath9 failed; restoring client"; /usr/sbin/wpa_supplicant -s -iath0 -c /etc/wpa_supplicant.conf & return 1; }
  sleep 1
  _t=0; while [ "$_t" -lt 5 ] && ! $IP link set "$_dongle" name ath0 2>>"$LOG"; do sleep 1; _t=$((_t + 1)); done
  [ "$_t" -lt 5 ] || { log "wifi: rename dongle->ath0 failed"; $IP link set ath9 name ath0 2>/dev/null; /usr/sbin/wpa_supplicant -s -iath0 -c /etc/wpa_supplicant.conf & return 1; }
  ifconfig ath9 up 2>/dev/null; ifconfig ath0 up 2>/dev/null
  /usr/sbin/wpa_supplicant -s -iath0 -c /etc/wpa_supplicant.conf >> "$LOG" 2>&1 &
  udhcpc -i ath0 -n -q 2>>"$LOG" || log "wifi: DHCP on dongle ath0 failed (fallback watchdog keeps built-in in reserve)"
  log "wifi: dongle is ath0; built-in standby is ath9"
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
  ble) ble_dongle_start ;;
  role) role ;;
  status) echo "role=$(role)"; dongle_dir 2>/dev/null || echo "dongle set: none mounted/found" ;;
  *) echo "usage: $0 ensure-host|load eth|storage|wifi|ble|storage|wifi|ble|role|status" >&2; exit 2 ;;
esac
