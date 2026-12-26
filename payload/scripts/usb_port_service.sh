#!/bin/sh
# USB port service for Linux 6.18 (Sprint 2, KERNEL6_SPRINT2_USB_DONGLES_FIXES_PROMPT).
# On stock 2.6.31 this exits at once: USB Ethernet there keeps its own service.
#
# Port policy (/data/codex/usb_port.conf, MODE=auto|device|host, default auto):
#   - every boot starts as gadget: melodious-usbd owns the port as 046d:c129, so the
#     Setup Wizard's USB steps work; the recovery serial gadget is never bound here.
#   - auto: if a PC configures the gadget within 15 s, stay gadget for the boot.
#     Otherwise, when a host feature is enabled (USB Ethernet, the 5 GHz dongle or
#     the BLE dongle), switch to host. Supported power setup ONLY: a powered OTG
#     Y-adapter, everything connected before power-on (docs: the hub cannot supply
#     VBUS; hot-plugging a hungry adapter can brown-out the hub).
#   - device/host force the role. A recovery boot never reaches this service.
#
# The dongle drivers live in the dongle set on mtd5 (staged with stage-dongle-set.sh).
# This service mounts that store read-only, loads modules with insmod in load.list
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
RUN_DIR=${USBPORT_RUN_DIR:-/var/run}
ROLE_FILE=${USBPORT_ROLE_FILE:-/sys/bus/platform/devices/1b000000.usb/ci_hdrc.0/role}
STORE=${USBPORT_STORE:-/mnt/k6-dongle}
STATE=${USBPORT_STATE:-/var/run/codex-usb-port.state}
# Optional dongle set locations, in priority order. Each is searched for the ONE set ID
# this image was built with (USBPORT_DONGLE_ID_FILE, written by /init from the value
# compiled into the image, the same way MODULE_SET_ID is pinned): a set that only agrees
# with itself, or one from another build, is refused.
DONGLE_ID_FILE=${USBPORT_DONGLE_ID_FILE:-/ram/codex-dongle-id}
DONGLE_DATA_ROOT=${USBPORT_DATA_ROOT:-/data/kernel6/dongle}
DONGLE_USB_ROOT=${USBPORT_USB_ROOT:-/mnt/usb-storage/kernel6/dongle}
DONGLE_CACHE_ROOT=${USBPORT_CACHE_ROOT:-$STORE/kernel6/dongle}
# The read-only SquashFS-xz dongle pack (build.sh package_pack; staged by stage-pack.sh).
# It is searched first, in the same data -> usb -> cache order, and is only ever mounted
# read-only by loop after its SHA-256 matched DONGLE_PACK_ID_FILE (written by /init from the
# value compiled into this image, exactly like the dongle set ID).
DONGLE_PACK_ID_FILE=${USBPORT_DONGLE_PACK_ID_FILE:-/ram/codex-dongle-pack-id}
DONGLE_PACK_DATA_ROOT=${USBPORT_DONGLE_PACK_DATA_ROOT:-/data/kernel6/packs}
DONGLE_PACK_USB_ROOT=${USBPORT_DONGLE_PACK_USB_ROOT:-/mnt/usb-storage/kernel6/packs}
DONGLE_PACK_CACHE_ROOT=${USBPORT_DONGLE_PACK_CACHE_ROOT:-$STORE/kernel6/packs}
DONGLE_PACK_MNT=${USBPORT_DONGLE_PACK_MNT:-/mnt/k6-dongle-pack}
# Removable media can change under us between verifying and mounting, so a pack found on USB
# is copied here, re-verified, and mounted from the RAM copy.
DONGLE_PACK_RAM_ROOT=${USBPORT_DONGLE_PACK_RAM_ROOT:-/var/volatile/k6-dongle-pack}
# The slim root's BusyBox 1.37 carries losetup; attach the verified pack to a
# free loop device and release it when the pack is unmounted.
# Removable media can change under us between verifying and loading, so a set found on USB
# is copied here and loaded from RAM: the bytes insmod gets are the bytes that verified.
DONGLE_RAM_ROOT=${USBPORT_RAM_ROOT:-/var/volatile/k6-dongle}
# Loads share the mount points above, so they take turns.
DONGLE_LOCK=${USBPORT_DONGLE_LOCK:-/var/volatile/k6-dongle.lock}
link_target() { readlink "$1" 2>/dev/null; }

# losetup is one BusyBox applet away in the slim root: find a free device, attach
# the file, and detach it on cleanup.
loop_attach() {
  _loop=$(losetup -f 2>/dev/null) || return 1
  [ -n "$_loop" ] || return 1
  losetup "$_loop" "$1" >/dev/null 2>&1 || return 1
  echo "$_loop"
}
loop_detach() { losetup -d "$1" >/dev/null 2>&1 || true; }

log() { echo "$(date) usb-port: $*" >> "$LOG" 2>/dev/null || true; }
is_k6() { case "$(uname -r 2>/dev/null)" in 6.*) return 0 ;; *) return 1 ;; esac; }
role() { cat "$ROLE_FILE" 2>/dev/null || echo unknown; }

# melodious-usbd owns the gadget side: stop it before the role leaves gadget (it
# exits 0 on SIGINT), start it once the role is back.
USBD=${USBPORT_USBD:-/data/codex/bin/melodious-usbd}
usbd_stop() {
  pidof melodious-usbd >/dev/null 2>&1 || return 0
  killall -INT melodious-usbd 2>/dev/null
  _t=0
  while [ "$_t" -lt 5 ] && pidof melodious-usbd >/dev/null 2>&1; do sleep 1; _t=$((_t + 1)); done
  pidof melodious-usbd >/dev/null 2>&1 && killall -KILL melodious-usbd 2>/dev/null
  return 0
}

set_role() {
  [ -w "$ROLE_FILE" ] || { log "role file not writable; cannot switch to $1"; return 1; }
  [ "$1" = host ] && usbd_stop
  echo "$1" > "$ROLE_FILE" 2>>"$LOG" || { log "role write to $1 failed"; return 1; }
  log "role -> $1"
  [ "$1" = gadget ] && [ -x "$USBD" ] && ! pidof melodious-usbd >/dev/null 2>&1 && "$USBD" -s >/dev/null 2>&1 &
  return 0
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

sha_of() { sha256sum "$1" 2>/dev/null | sed 's/ .*//'; }

# The one dongle set ID this image was built with. Never taken from the set being loaded.
dongle_id() {
  _id=$(cat "$DONGLE_ID_FILE" 2>/dev/null) || return 1
  case "$_id" in
    *[!0-9a-f]*|"") return 1 ;;
  esac
  [ "${#_id}" -eq 64 ] || return 1
  echo "$_id"
}

# A manifest path must be relative, must not climb out of the set, and must name a regular
# file that is not a symlink. Rejects "..", absolute paths, directories and links.
safe_member() {
  case "$1" in
    /*|*..*|"") return 1 ;;
  esac
  [ -f "$2/$1" ] && [ ! -L "$2/$1" ]
}

# verify_member DIR NAME HASH: one consumed file, exactly as the manifest names it.
verify_member() {
  safe_member "$2" "$1" || return 1
  [ "$(sha_of "$1/$2")" = "$3" ]
}

# verify_set DIR ID: the directory is this build's set and its manifest hashes to ID.
verify_set() {
  [ -d "$1" ] && [ ! -L "$1" ] || return 1
  [ -f "$1/SHA256SUMS" ] && [ ! -L "$1/SHA256SUMS" ] || return 1
  [ "$(sha_of "$1/SHA256SUMS")" = "$2" ] || return 1
  _n=0
  while read -r _h _name _extra; do
    [ -z "$_extra" ] || return 1
    safe_member "$_name" "$1" || return 1
    [ "$(sha_of "$1/$_name")" = "$_h" ] || return 1
    _n=$((_n + 1))
  done < "$1/SHA256SUMS"
  [ "$_n" -gt 0 ]
}

# manifest_hash DIR NAME: the hash the manifest lists for NAME, or empty.
manifest_hash() {
  awk -v n="$2" '$2 == n { print $1; exit }' "$1/SHA256SUMS" 2>/dev/null
}

mount_store() {
  _mtd_dev=/dev/mtdblock5
  if [ -r /proc/mtd ]; then
    while IFS= read -r _line; do
      case "$_line" in mtd[0-9]*:*) ;; *) continue ;; esac
      _dev=${_line%%:*}
      _lbl=${_line#*\"}
      _lbl=${_lbl%\"*}
      if [ "$_lbl" = store ] || [ "$_lbl" = cache ]; then
        _mtd_dev="/dev/mtdblock${_dev#mtd}"
        break
      fi
    done < /proc/mtd
  fi
  [ -d "$STORE" ] || mkdir -p "$STORE" 2>/dev/null
  mount -t jffs2 -o ro,nodev,nosuid,noexec "$_mtd_dev" "$STORE" 2>>"$LOG" ||
    { log "dongle store mount failed"; return 1; }
  return 0
}

# The one dongle pack ID this image was built with: the SHA-256 of the pack file itself.
dongle_pack_id() {
  _pid=$(cat "$DONGLE_PACK_ID_FILE" 2>/dev/null) || return 1
  case "$_pid" in
    *[!0-9a-f]*|"") return 1 ;;
  esac
  [ "${#_pid}" -eq 64 ] || return 1
  echo "$_pid"
}

# verify_pack FILE ID: a regular file (no symlink) whose SHA-256 is this build's pack ID.
verify_pack() {
  [ -f "$1" ] && [ ! -L "$1" ] || return 1
  [ "$(sha_of "$1")" = "$2" ]
}

# find_pack ID: set PACK_KIND and PACK_FILE for the first location, in data -> usb -> cache
# order, that holds a pack whose SHA-256 is this build's, and succeed. Never selects an
# unverified path. Call it without a command substitution: it mounts mtd5 for the cache
# location and records that in WE_MOUNTED_STORE.
find_pack() {
  _we=0
  for _kind in data usb cache; do
    case "$_kind" in
      data) _root=$DONGLE_PACK_DATA_ROOT ;;
      usb)  _root=$DONGLE_PACK_USB_ROOT ;;
      cache)
        [ -d "$DONGLE_PACK_CACHE_ROOT" ] || { mount_store && _we=1; } || continue
        _root=$DONGLE_PACK_CACHE_ROOT ;;
    esac
    _file="$_root/$1/dongle.sqfs"
    [ -f "$_file" ] && [ ! -L "$_file" ] || continue
    if ! verify_pack "$_file" "$1"; then
      log "dongle pack at $_kind does not verify; trying the next location"
      continue
    fi
    if [ "$_kind" = usb ]; then
      _ram="$DONGLE_PACK_RAM_ROOT/$1"
      mkdir -p "$_ram" 2>/dev/null || { log "cannot create $_ram"; continue; }
      cp "$_file" "$_ram/dongle.sqfs" 2>>"$LOG" || { log "cannot copy the dongle pack to RAM"; continue; }
      if ! verify_pack "$_ram/dongle.sqfs" "$1"; then
        log "the RAM copy of the dongle pack does not verify"
        rm -f "$_ram/dongle.sqfs" 2>/dev/null
        continue
      fi
      _file="$_ram/dongle.sqfs"
    fi
    WE_MOUNTED_STORE=$_we
    PACK_KIND=$_kind
    PACK_FILE=$_file
    echo "$_kind $_file"
    return 0
  done
  # Nothing selected: do not leave a read-only mtd5 mount behind.
  [ "$_we" = 1 ] && umount "$STORE" 2>/dev/null || true
  return 1
}

# pack_dir: mount the verified dongle pack read-only by loop and succeed with it mounted.
# Nothing is mounted unless the pack's SHA-256 matched the ID compiled into this image.
PACK_LOOP=
PACK_MOUNTED=0
PACK_KIND=
PACK_FILE=
WE_MOUNTED_STORE=0
pack_dir() {
  _pid=$(dongle_pack_id) || return 1
  find_pack "$_pid" > /dev/null || { log "no verified dongle pack for this build in any location"; return 1; }
  mkdir -p "$DONGLE_PACK_MNT" 2>/dev/null
  _loop=$(loop_attach "$PACK_FILE") || { log "losetup could not attach the verified dongle pack"; dongle_cleanup; return 1; }
  if ! mount -t squashfs -o ro,nodev,nosuid,noexec "$_loop" "$DONGLE_PACK_MNT" 2>>"$LOG"; then
    log "the verified dongle pack could not be mounted read-only"
    loop_detach "$_loop"
    dongle_cleanup
    return 1
  fi
  PACK_LOOP=$_loop
  PACK_MOUNTED=1
  log "dongle pack $_pid verified on $PACK_KIND and mounted read-only"
  return 0
}

# Undo whatever dongle_dir set up: the pack mount and its loop device, and any mtd5 mount.
dongle_cleanup() {
  if [ "$PACK_MOUNTED" = 1 ]; then
    umount "$DONGLE_PACK_MNT" 2>/dev/null || true
    [ -n "$PACK_LOOP" ] && loop_detach "$PACK_LOOP"
    PACK_MOUNTED=0
    PACK_LOOP=
  fi
  # -l: a staging script running right now has its own copy of the pack mount, and that keeps mtd5 busy.
  [ "$WE_MOUNTED_STORE" = 1 ] && umount -l "$STORE" 2>/dev/null || true
  WE_MOUNTED_STORE=0
}

# find_set: set SET_KIND and SET_SRC for the first location that holds this build's set and
# verifies, and succeed. Never selects an unverified path. Call it without a command
# substitution: it mounts mtd5 for the cache location and records that in WE_MOUNTED_STORE.
find_set() {
  _id=$(dongle_id) || { log "no trusted dongle set ID at $DONGLE_ID_FILE; refusing to load any set"; return 1; }
  _we_mounted=0
  for _kind in data usb cache; do
    case "$_kind" in
      data) _root=$DONGLE_DATA_ROOT ;;
      usb)  _root=$DONGLE_USB_ROOT ;;
      cache)
        [ -d "$DONGLE_CACHE_ROOT" ] || { mount_store && _we_mounted=1; } || continue
        _root=$DONGLE_CACHE_ROOT ;;
    esac
    _dir="$_root/$_id"
    [ -d "$_dir" ] || continue
    if verify_set "$_dir" "$_id"; then
      log "dongle set $_id verified on $_kind"
      WE_MOUNTED_STORE=$_we_mounted
      SET_KIND=$_kind
      SET_SRC=$_dir
      echo "$_kind $_dir"
      return 0
    fi
    log "dongle set at $_kind does not verify; trying the next location"
  done
  # Nothing selected: do not leave a read-only mtd5 mount behind.
  [ "$_we_mounted" = 1 ] && umount "$STORE" 2>/dev/null || true
  log "no verified dongle set for this build in any location"
  return 1
}

# dongle_dir: set DONGLE_SRC to the verified directory to load from and succeed: the pack
# mounted read-only by loop when this build has one, else the extracted set (RAM-backed when
# it came off USB). Call dongle_cleanup when done, both in a block that has DONGLE_LOCK open as fd 9:
# leaving that block lets the next load in.
SET_KIND=
SET_SRC=
DONGLE_SRC=
dongle_dir() {
  flock 9
  DONGLE_SRC=
  if pack_dir; then
    DONGLE_SRC=$DONGLE_PACK_MNT
    return 0
  fi
  find_set > /dev/null || return 1
  case "$SET_KIND" in
    data|cache) DONGLE_SRC=$SET_SRC; return 0 ;;
  esac
  # USB: copy the verified set to RAM, then verify the copy, and load from the copy.
  _id=$(dongle_id) || return 1
  _ram="$DONGLE_RAM_ROOT/$_id"
  if ! verify_set "$_ram" "$_id" 2>/dev/null; then
    rm -rf "$_ram" 2>/dev/null
    mkdir -p "$_ram" 2>/dev/null || { log "cannot create $_ram"; return 1; }
    while read -r _h _name _extra; do
      case "$_name" in */*) mkdir -p "$_ram/${_name%/*}" 2>/dev/null ;; esac
      cp "$SET_SRC/$_name" "$_ram/$_name" 2>>"$LOG" || { log "cannot copy $_name to RAM"; return 1; }
    done < "$SET_SRC/SHA256SUMS"
    cp "$SET_SRC/SHA256SUMS" "$_ram/SHA256SUMS" 2>>"$LOG" || return 1
    verify_set "$_ram" "$_id" || { log "the RAM copy of the dongle set does not verify"; rm -rf "$_ram" 2>/dev/null; return 1; }
    log "dongle set copied from USB to RAM and re-verified"
  fi
  DONGLE_SRC=$_ram
  return 0
}

install_firmware() { # $1 = verified dongle dir: approved blobs (flat fw/), one-time copy-up
  for _pair in "fw/mt7610u.bin mediatek/mt7610u.bin" "fw/rtl8761bu_fw.bin rtl_bt/rtl8761bu_fw.bin" \
               "fw/rtl8761bu_config.bin rtl_bt/rtl8761bu_config.bin" "fw/regulatory.db regulatory.db" "fw/rtw8822b_fw.bin rtw88/rtw8822b_fw.bin" "fw/rtl8822b_fw.bin rtl_bt/rtl8822b_fw.bin" "fw/rtl8822b_config.bin rtl_bt/rtl8822b_config.bin"; do
    _src=${_pair%% *}; _dst=${_pair##* }
    [ -f "$1/$_src" ] || continue
    # Only install a blob the verified manifest lists, with the hash it lists.
    _want=$(manifest_hash "$1" "$_src")
    [ -n "$_want" ] || { log "firmware $_src is not in the verified manifest; not installing"; continue; }
    verify_member "$1" "$_src" "$_want" || { log "firmware $_src does not match the manifest; not installing"; continue; }
    if [ ! -f "/lib/firmware/$_dst" ]; then
      # Older versions made regulatory.db a folder and put the file inside it.
      if [ -d "/lib/firmware/$_dst" ]; then
        rm -f "/lib/firmware/$_dst/$_dst"
        rmdir "/lib/firmware/$_dst" 2>>"$LOG" || continue
      fi
      mkdir -p "$(dirname "/lib/firmware/$_dst")" 2>/dev/null
      cp "$1/$_src" "/lib/firmware/$_dst" 2>>"$LOG" && log "firmware installed: $_dst"
    fi
  done
}

loaded() { grep -q "^$1 " /proc/modules 2>/dev/null; }

# load_group eth|storage|wifi|ble: load.list is dependency-ordered; group members and
# their dongle-set dependencies are exactly the modules listed for the group below.
# Nothing is loaded that the verified manifest does not name with the hash it names.
load_group() {
  _group=$1
  is_k6 || return 0
  dongle_dir || return 1
  _dir=$DONGLE_SRC
  install_firmware "$_dir"
  case "$_group" in
    eth)     _want="usbnet mii libphy phylink r8152 asix ax88179_178a cdc_ether cdc_ncm" ;;
    storage) _want="scsi_mod sd_mod usb_storage fat vfat ext4 jbd2 mbcache nls_base nls_cp437 nls_iso8859_1 crc16" ;;
    wifi)    _want="mt76 mt76_usb mt76x02_lib mt76x02_usb mt76x0_common mt76x0u mt76x2_common mt76x2u rtw88_core rtw88_usb rtw88_8822b rtw88_8822bu" ;;
    ble)     _want="btusb" ;;
    *) log "unknown group $_group"; dongle_cleanup; return 1 ;;
  esac
  ensure_host || { dongle_cleanup; return 1; }
  if [ "$_group" = ble ] && [ ! -e /sys/class/bluetooth/hci0 ]; then
    log "ble: hci0 not up yet; refusing to load btusb (it must never claim hci0)"
    dongle_cleanup
    return 1
  fi
  # expand the group to its dependency closure (dongle.dep: "mod.ko: dep.ko ...")
  _dephash=$(manifest_hash "$_dir" dongle.dep)
  if [ -n "$_dephash" ] && verify_member "$_dir" dongle.dep "$_dephash"; then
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
  else
    log "dongle.dep missing or not in the verified manifest; loading the group as listed"
  fi
  _listhash=$(manifest_hash "$_dir" load.list)
  if [ -z "$_listhash" ] || ! verify_member "$_dir" load.list "$_listhash"; then
    log "load.list missing or not in the verified manifest; refusing to load anything"
    dongle_cleanup
    return 1
  fi
  while read -r _m; do
    _name=${_m%.ko}
    _mod=$(echo "$_name" | tr '-' '_')
    case " $_want " in *" $_mod "*) ;; *) continue ;; esac
    loaded "$_mod" && continue
    # The exact bytes that verified are the bytes that load.
    _mh=$(manifest_hash "$_dir" "$_m")
    if [ -z "$_mh" ] || ! verify_member "$_dir" "$_m" "$_mh"; then
      log "load skipped: $_m is not in the verified manifest or does not match it"
      continue
    fi
    insmod "$_dir/$_m" >> "$LOG" 2>&1 && log "loaded $_m" || log "load failed: $_m"
  done < "$_dir/load.list"
  dongle_cleanup
} 9> "$DONGLE_LOCK"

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
  _d=$(link_target "$NETSYS/ath0/device/driver")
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
    _drv=$(link_target "$_d/device/driver")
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
  which wpa_cli >/dev/null 2>&1 || return 0
  _t=0
  while [ "$_t" -lt "$ASSOC_WAIT" ]; do
    wpa_cli -i ath0 status 2>/dev/null | grep -q '^wpa_state=COMPLETED' && return 0
    sleep 1; _t=$((_t + 1))
  done
  return 1
}

# Stops the DHCP client on $1 only (boot's ifup and dhcp_client both use
# /var/run/udhcpc.<if>.pid), so a Wi-Fi switch leaves the wired client alone.
stop_dhcp_client() {
  _pid=$(cat "$RUN_DIR/udhcpc.$1.pid" 2>/dev/null)
  case "$_pid" in *[!0-9]*|"") return 0 ;; esac
  kill "$_pid" 2>/dev/null
  _t=0
  while kill -0 "$_pid" 2>/dev/null && [ "$_t" -lt 5 ]; do sleep 1; _t=$((_t + 1)); done
  kill -9 "$_pid" 2>/dev/null
  return 0
}

# DHCP on $1 the way boot runs it, minus -b: -n fails if no first lease comes;
# after one, udhcpc forks to the background and keeps renewing it (-q would
# quit and let the lease lapse). The pid file is the one the egress guard's
# network_supervision checks, so it sees this client and does not start another.
dhcp_client() {
  stop_dhcp_client "$1"
  udhcpc -R -p "$RUN_DIR/udhcpc.$1.pid" -i "$1" -H HarmonyHub -nS
}

# Client on ath0 after a rename: supplicant, association, DHCP. $1 = gate:
# when 1, association/DHCP failure is an error (promotion); when 0 it is
# only logged (fallback is the last resort and stays up regardless).
start_client() {
  start_supplicant
  sleep 1
  if [ "$1" = 1 ]; then
    assoc_ok || { log "wifi: ath0 did not associate within ${ASSOC_WAIT}s"; return 1; }
    dhcp_client ath0 >> "$LOG" 2>&1 || { log "wifi: DHCP on ath0 failed"; return 1; }
  else
    dhcp_client ath0 >> "$LOG" 2>&1 || log "wifi: DHCP on ath0 failed (supplicant keeps retrying)"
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
  killall wpa_supplicant 2>/dev/null; stop_dhcp_client ath0; sleep 1
  ifconfig ath0 down 2>/dev/null
  [ -n "$1" ] && ip link set ath0 name "$1" 2>>"$LOG"
  if [ -e "$NETSYS/ath9" ]; then
    ifconfig ath9 down 2>/dev/null
    ip link set ath9 name ath0 2>>"$LOG" || { log "wifi: rename ath9->ath0 failed"; return 1; }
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
  killall wpa_supplicant 2>/dev/null; stop_dhcp_client ath0; sleep 1
  ifconfig ath0 down 2>/dev/null; ifconfig "$_dongle" down 2>/dev/null; sleep 1
  if ! ip link set ath0 name ath9 2>>"$LOG"; then
    log "wifi: rename ath0->ath9 failed; restoring client on built-in"
    ifconfig ath0 up 2>/dev/null; start_supplicant; rm -f "$PROMOTING"; return 1
  fi
  sleep 1
  _t=0
  while [ "$_t" -lt 5 ] && ! ip link set "$_dongle" name ath0 2>>"$LOG"; do sleep 1; _t=$((_t + 1)); done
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
  killall wpa_supplicant 2>/dev/null; stop_dhcp_client ath0; sleep 1
  ifconfig ath9 down 2>/dev/null
  ip link set ath9 name ath0 2>>"$LOG" || { log "wifi: fallback rename ath9->ath0 failed"; return 1; }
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
  dhcp_client "$_if" 2>>"$LOG" && log "eth: $_if has DHCP lease; wired preferred, Wi-Fi kept as safety net"     || { log "eth: DHCP on $_if failed; Wi-Fi remains primary"; return 1; }
  echo "eth $_if" > "$STATE.eth" 2>/dev/null || true
}

ble_dongle_start() { # kernel side only: hci1 up, hci0 (hal's CSR8811) untouched
  _t=0
  while [ "$_t" -lt 30 ] && [ ! -e /sys/class/bluetooth/hci0 ]; do sleep 1; _t=$((_t + 1)); done
  load_group ble || return 1
  _t=0
  while [ "$_t" -lt 15 ] && [ ! -e /sys/class/bluetooth/hci1 ]; do sleep 1; _t=$((_t + 1)); done
  [ -e /sys/class/bluetooth/hci1 ] || { log "ble: no hci1 appeared (dongle absent or firmware refused)"; return 1; }
  # Keep bluetoothd off hci1: codex_ble binds it with HCI_CHANNEL_USER, and bind() refuses a
  # device that is up. With -P mgmtops (the 6.18 Write Class fix) bluetoothd uses hciops,
  # which takes an exclusive HCI_CHANNEL_RAW open of any adapter it enables, so a failed
  # "down" here means bluetoothd already holds hci1 and codex_ble cannot bind it. That used
  # to be swallowed; report it instead of leaving a half-claimed dongle.
  if hciconfig hci1 down 2>>"$LOG"; then
    log "ble: dongle present as hci1 (kept down for codex_ble); hci0 unaffected"
    echo "hci1 present" > "$STATE.ble" 2>/dev/null || true
    return 0
  fi
  log "ble: could not bring hci1 down (bluetoothd holds it?); codex_ble will not be able to bind it"
  echo "hci1 busy" > "$STATE.ble" 2>/dev/null || true
  return 1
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
  status) echo "role=$(role)"; wifi_status_lines
          echo "dongle_id=$(dongle_id 2>/dev/null || echo none)"
          echo "dongle_pack_id=$(dongle_pack_id 2>/dev/null || echo none)"
          if dongle_dir 2>/dev/null; then
            echo "dongle set: verified at $DONGLE_SRC"
            dongle_cleanup
          else
            echo "dongle set: none verified"
          fi 9> "$DONGLE_LOCK" ;;
  *) echo "usage: $0 ensure-host|load eth|storage|wifi|wifi-promote|wifi-fallback|wifi-watchdog|wifi-status|ble|role|status" >&2; exit 2 ;;
esac
