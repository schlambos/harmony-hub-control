#!/bin/sh
[ -f /etc/melodious-off ] && exit 0
PATH=/data/codex/bin:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin
# RAM, capped, one rotation: on 6.18 every /cache write lands on mtd4, and an
# uncapped log there eventually fills the partition the hub boots from. The
# flash breadcrumb (codex_breadcrumb.sh) keeps what has to survive a reboot.
LOG=/var/volatile/codex-init.log
LOG_MAX_BYTES=32768
HUB_ID=$(cat /data/codex/hub_id 2>/dev/null)
case "$HUB_ID" in
  *[!0-9]*|"") HUB_ID="" ;;
esac

# Keep the log at 32 KB plus one rotation. Called before each of our own
# appends; the guard's monitor loop also calls it on a slow tick, so a daemon
# that only writes through its inherited stdout cannot grow it without bound.
rotate_log() {
  [ -f "$LOG" ] || return 0
  _n=$(wc -c < "$LOG" 2>/dev/null | tr -d "[:space:]")
  case "$_n" in ''|*[!0-9]*) return 0 ;; esac
  [ "$_n" -gt "$LOG_MAX_BYTES" ] || return 0
  rm -f "$LOG.1"
  mv "$LOG" "$LOG.1"
}

rotate_log
echo "$(date) codex init start" >> "$LOG"

# 3.0 retired these. An upgraded 2.x install may still carry them on mtd4;
# removing them frees the 422 KiB busybox-extra cost and leaves no shadow
# BusyBox that PATH or an old script could pick up.
rm -f /data/codex/bin/busybox-extra /data/codex/bin/k6-insmod /data/codex/bin/k6-loop

# #575: the flash breadcrumb's cap is enforced before anything else Melodious
# writes to flash — a /data that rc1's untrimmed log filled cannot even take
# the Dropbear wrapper rewrite below. The trim's memory is bounded by the cap,
# not by the file, so an rc1-grown multi-MB log costs the same as an empty
# one; a trim that still fails is logged, and the breadcrumb then refuses
# every append itself (fail closed), so this boot is what repairs a hub that
# had been rebooting in a loop.
if [ -x /data/codex/codex_breadcrumb.sh ]; then
  if ! /data/codex/codex_breadcrumb.sh enforce >> "$LOG" 2>&1; then
    rotate_log
    echo "$(date) codex breadcrumb: could not enforce the last-boot.log cap; no breadcrumb lines are added until it succeeds" >> "$LOG"
  fi
fi
# Command ingress is independent of the network and the Harmony engine.
# Bind failure is also the singleton guard if init is called again.
if [ -x /data/codex/bin/plugin-service ]; then
  (
    while [ ! -f /etc/melodious-off ]; do
      /data/codex/bin/plugin-service
      case $? in
        1|3) break ;; # listener already owned, or below the RAM floor
      esac
      sleep 1
    done
  ) </dev/null >/dev/null 2>&1 &
fi

# An unconverted hub keeps its 2.x TV daemon, including when the repository is
# offline. Once the plugin is installed, plugin-service owns the compatibility
# port and the legacy service stays stopped. A missing or older conversion
# script fails safe toward the working legacy daemon.
legacy_tv_needed() {
  [ -f /data/codex/bundled_plugins.sh ] || return 0
  sh /data/codex/bundled_plugins.sh legacy "$1"
  case $? in 0|2) return 0 ;; *) return 1 ;; esac
}

if [ -x /data/codex/androidtv_service.sh ] && legacy_tv_needed com.melodious.androidtv; then
  /data/codex/androidtv_service.sh >/dev/null 2>&1 &
fi

if [ -x /data/codex/webos_service.sh ] && legacy_tv_needed com.melodious.webos; then
  /data/codex/webos_service.sh >/dev/null 2>&1 &
fi

if [ -z "$HUB_ID" ]; then
  echo "$(date) missing numeric /data/codex/hub_id; skipping HBus startup actions" >> "$LOG"
fi

if [ -x /data/codex/offline_egress_guard.sh ]; then
  # The guard has been seen to exit mid-boot, leaving the default route to
  # come back on the next DHCP renewal. Respawn it if it ever stops.
  (
    while true; do
      /data/codex/offline_egress_guard.sh monitor
      # monitor also returns at once when another guard owns the pid file
      if [ ! -f /var/run/codex-offline-egress.pid ]; then
        rotate_log
        echo "$(date) codex offline egress guard exited; restarting" >> "$LOG"
      fi
      sleep 5
    done
  ) >> "$LOG" 2>&1 &
fi

if [ -x /data/codex/bin/dropbear ]; then
  # The same wrapper as payload/scripts/dropbear. Password logins stay on by
  # default (the way back in if the SSH key is lost); /data/codex/ssh_key_only.conf
  # set to 1 starts Dropbear with -s -g, key logins only (docs/SECURITY.md).
  # Write the wrapper beside the old one and rename it in: truncating
  # /usr/sbin/dropbear in place would leave SSH with an empty wrapper if
  # flash filled up mid-write at boot.
  _wrapper_tmp=/usr/sbin/dropbear.codex-new
  if printf '%s\n' '#!/bin/sh' \
    '# Key-only SSH (no password logins, root included) while ssh_key_only.conf says 1.' \
    '[ "$(cat /data/codex/ssh_key_only.conf 2>/dev/null)" = "1" ] && set -- -s -g "$@"' \
    'exec /data/codex/bin/dropbear -K 300 "$@"' > "$_wrapper_tmp" &&
    chmod 755 "$_wrapper_tmp" && mv -f "$_wrapper_tmp" /usr/sbin/dropbear; then
    :
  else
    rm -f "$_wrapper_tmp"
  fi
  # A Dropbear started with the other setting (the root tool's runs with
  # -s -g) is restarted with this one.
  if [ "$(cat /data/codex/ssh_key_only.conf 2>/dev/null)" = "1" ]; then
    if ps | grep '[d]ropbear' >/dev/null 2>&1 && ! ps | grep '[d]ropbear.* -s -g' >/dev/null 2>&1; then
      killall dropbear 2>/dev/null || true
      /usr/sbin/dropbear
    elif ! ps | grep '[d]ropbear' >/dev/null 2>&1; then
      /usr/sbin/dropbear
    fi
  elif ps | grep '[d]ropbear.* -s -g' >/dev/null 2>&1; then
    killall dropbear 2>/dev/null || true
    /usr/sbin/dropbear
  elif ! ps | grep '[d]ropbear' >/dev/null 2>&1; then
    /usr/sbin/dropbear
  fi
fi

# What the setup doesn't use doesn't run (docs/ARCHITECTURE.md, "What runs
# while the hub is idle"): the Bluetooth keyboard helpers are only any use to a
# hub that has such a device, and start the moment the web app pairs or adds
# one (codex_webui), with no restart. The network TV workers are plugin
# workers, started and kept by plugin-service; only an unconverted legacy TV
# uses the service loops above.
#
# A Bluetooth target of the hub's keyboard: saved in the web app
# (bt-devices.json), or the last one paired or picked (bthid_target,
# bthid_profile). bt-devices.json is one long line: tr splits it so grep never
# holds the whole file.
bt_keyboard_configured() {
  [ -s /data/codex/bthid_target ] && return 0
  [ -s /data/codex/bthid_profile ] && return 0
  [ -f /data/codex/bt-devices.json ] || return 1
  tr ',' '\n' < /data/codex/bt-devices.json | grep bdaddr >/dev/null 2>&1
}

if [ -x /data/codex/bin/codex_bt_pair_agent ] && bt_keyboard_configured; then
  bt_hid_running() {
    BT_HID_PID=$(cat /var/run/codex-bt-hid-control.pid 2>/dev/null)
    [ -n "$BT_HID_PID" ] && kill -0 "$BT_HID_PID" 2>/dev/null &&
      tr '\000' ' ' < "/proc/$BT_HID_PID/cmdline" 2>/dev/null |
      grep 'hid-control-daemon' >/dev/null 2>&1
  }
  # The agent exits at once ("HCI bind failed: No such device") if hci0 is
  # not up yet, which it often isn't this early in boot. Wait for the
  # controller in the background, start the agent, and retry until it stays.
  # Its log lives in RAM: a redirect into a full /cache fails before the
  # agent runs, so every retry would silently do nothing.
  (
    TRIES=0
    while [ "$TRIES" -lt 40 ]; do
      if bt_hid_running; then
        exit 0
      fi
      if hciconfig hci0 2>/dev/null | grep 'UP RUNNING' >/dev/null 2>&1; then
        rm -f /var/run/codex-bt-hid-control.pid
        /data/codex/bin/codex_bt_pair_agent btkeyboard 600 --hid-control-daemon \
          > /var/volatile/codex-bt-hid-control.log 2>&1 &
        echo $! > /var/run/codex-bt-hid-control.pid
      fi
      TRIES=$((TRIES + 1))
      sleep 3
    done
    rotate_log
    echo "$(date) codex_bt_pair_agent did not stay up; Bluetooth HID control unavailable" >> "$LOG"
  ) &
fi

# The engine/hal connection broker (Phase B of
# REVIEW_PERSISTENT_HUB_CONNECTIONS.md).  It replaces ~47 short-lived engine
# websockets a minute with one, at the cost of a small resident process, so it
# only starts where there is RAM for it: on a 32 MB hub (skin 97) codex_webui
# stays on Phase A's zero-resident in-process path, which is what the fallback
# is for anyway.
if [ -x /data/codex/bin/codex_hubd ] && [ -x /data/codex/hubd_service.sh ]; then
  MEMTOTAL=$(sed -n 's/^MemTotal: *\([0-9]*\).*/\1/p' /proc/meminfo 2>/dev/null)
  case "$MEMTOTAL" in ''|*[!0-9]*) MEMTOTAL=0 ;; esac
  if [ "$MEMTOTAL" -lt 40000 ]; then
    rotate_log
    echo "$(date) codex_hubd not started: ${MEMTOTAL} kB of RAM (needs 40000); codex_webui keeps its in-process path" >> "$LOG"
  else
    /data/codex/hubd_service.sh >/dev/null 2>&1 &
  fi
fi

if [ -x /data/codex/bin/codex_webui ]; then
  if ! ps | grep '[c]odex_webui' >/dev/null 2>&1; then
    /data/codex/bin/codex_webui 8080 >> "$LOG" 2>&1 &
  fi
fi

if [ -x /data/codex/bin/codex_bthid_keyboard ]; then
  mkdir -p /cache/bin
  # Temp name + rename, never ln -sf (which unlinks the working link
  # before recreating it): a full flash keeps the old link.
  rm -f /cache/bin/bthid_keyboard.codex-new-link
  ln -s /data/codex/bin/codex_bthid_keyboard /cache/bin/bthid_keyboard.codex-new-link 2>/dev/null &&
    mv -f /cache/bin/bthid_keyboard.codex-new-link /cache/bin/bthid_keyboard 2>/dev/null ||
    rm -f /cache/bin/bthid_keyboard.codex-new-link
  if bt_keyboard_configured; then
    BTHID_PID=$(cat /var/run/codex-bthid-keyboard.pid 2>/dev/null)
    if [ -z "$BTHID_PID" ] || ! kill -0 "$BTHID_PID" 2>/dev/null; then
      rm -f /var/run/codex-bthid-keyboard.pid
      /data/codex/bin/codex_bthid_keyboard >> "$LOG" 2>&1 &
    fi
  fi
fi

if [ -x /data/codex/ble_service.sh ]; then
  # W7 USB BLE dongle (6.18 + ENABLED=1 only; the service exits elsewhere).
  # Never blocks boot, Wi-Fi, hal or hci0.
  /data/codex/ble_service.sh >/dev/null 2>&1 &
fi

if [ -x /data/codex/recovery_ap.sh ]; then
  if [ ! -f /var/run/codex-recovery-monitor.pid ]; then
    /data/codex/recovery_ap.sh monitor >> "$LOG" 2>&1 &
    echo $! > /var/run/codex-recovery-monitor.pid
  fi
fi

(
  sleep 70
  if [ -n "$HUB_ID" ] && [ -x /data/codex/bin/codex_hbus ]; then
    /data/codex/bin/codex_hbus "$HUB_ID" "harmony.automation?discover" '{"gatewayType":"codexactivity"}' >> "$LOG" 2>&1
    /data/codex/bin/codex_hbus "$HUB_ID" "harmony.automation?discover" '{"gatewayType":"codexmqtt"}' >> "$LOG" 2>&1
  fi
) &

# The flash breadcrumb: one boot line (it waits for the Melodious version
# codex_webui publishes into RAM), the one-off fold of the old flash logs on
# the first boot after an update, and then a batched error flush every five
# minutes. Nothing here runs on an IR send or a state poll.
#
# The five-minute flush rides on recovery_ap.sh's monitor loop, which is
# awake every second anyway: one resident shell and one sleep instead of two
# of each (about 680 kB of RAM). Each flush is the same codex_breadcrumb.sh
# flush, cap and fail-closed rule included (#575). A hub whose recovery
# monitor isn't running, or is an older one without the flush, keeps the
# breadcrumb's own loop.
if [ -x /data/codex/codex_breadcrumb.sh ]; then
  /data/codex/codex_breadcrumb.sh boot >/dev/null 2>&1 &
  if [ -f /var/run/codex-recovery-monitor.pid ] &&
    grep 'codex_breadcrumb.sh flush' /data/codex/recovery_ap.sh >/dev/null 2>&1; then
    :
  else
    /data/codex/codex_breadcrumb.sh loop >/dev/null 2>&1 &
  fi
fi

echo "$(date) codex init done" >> "$LOG"
if [ -x /data/codex/usb_port_service.sh ]; then
  # Sprint 2 (6.18 only; the service exits at once on stock): host role and the
  # dongle drivers, only for features switched on in their conf files.
  # setsid: a plain & job dies with this shell's session before its 15 s gadget
  # window ends (seen on Hub 2); the daemon-style services survive, one-shots don't.
  setsid /data/codex/usb_port_service.sh ensure-host >> "$LOG" 2>&1 < /dev/null &
  if grep -q '^ENABLED=1$' /data/codex/usb_wifi_dongle.conf 2>/dev/null; then
    # Promotion (dongle -> ath0, built-in -> ath9) plus the fallback watchdog:
    # unplugging the dongle renames ath9 back to ath0 and restarts the client.
    # COUNTRY= in the same conf is picked up by save_wifi (web UI / portal).
    setsid /data/codex/usb_port_service.sh wifi >> "$LOG" 2>&1 < /dev/null &
    setsid /data/codex/usb_port_service.sh wifi-watchdog >> "$LOG" 2>&1 < /dev/null &
  fi
  if grep -q '^ENABLED=1$' /data/codex/usb_ble_dongle.conf 2>/dev/null; then
    setsid /data/codex/usb_port_service.sh ble >> "$LOG" 2>&1 < /dev/null &
  fi
fi

# Matter step 1 plumbing: zram unconditionally, then a bounded background
# attempt at the verified USB pack. It never blocks boot and starts nothing
# from the pack yet (step 2 installs /data/codex/matter_hook.sh).
if [ -x /data/codex/matter_usb.sh ]; then
  setsid /data/codex/matter_usb.sh boot >> "$LOG" 2>&1 < /dev/null &
fi
