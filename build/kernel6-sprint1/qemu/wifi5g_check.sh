#!/bin/sh
# Guest init for the two-radio 5 GHz USB Wi-Fi proof (qemu_test.sh wifi5g).
# Three mac80211_hwsim radios play the access point (ap0), the hub's built-in
# radio (wlan0, renamed ath0 like the real /init does) and the USB dongle
# (wlan1). The subjects are the product scripts themselves:
# payload/scripts/usb_port_service.sh (wifi-promote / wifi-fallback) and
# payload/scripts/recovery_ap.sh, driven exactly as init.sh drives them.
#   absent:   no wlan* beside ath0 -> bounded wait, built-in stays ath0
#   promote:  dongle wlan1 -> ath0, built-in -> ath9, supplicant on ath0,
#             /proc/net/wireless shows ath0 (what hal greps)
#   fallback: ath0 renamed away (the unplug) -> guard renames ath9 -> ath0
#             and the built-in re-associates
#   recovery: after re-promotion, recovery_ap.sh runs its AP on ath9 while
#             ath0 (the dongle) exists, with the built-in's SSID suffix
set -u

mount -t proc proc /proc 2>/dev/null
mount -t sysfs sysfs /sys 2>/dev/null
mount -t devtmpfs devtmpfs /dev 2>/dev/null
mkdir -p /var/run /tmp /fixture /data/codex/bin /var/volatile
chmod +x /fixture/wpa_supplicant /fixture/wpa_cli 2>/dev/null
# The AP runs from a copy under another name: the product scripts killall
# wpa_supplicant when (re)starting the client, which on the hub is only ever
# the station; in the guest it must not kill the fixture AP.
cp /fixture/wpa_supplicant /fixture/wpa_ap_bin
chmod +x /fixture/wpa_ap_bin
# The product scripts call a bare udhcpc (the hub's stock default script
# configures the lease there); point the guest's at the fixture script.
mkdir -p /usr/share/udhcpc
cp /fixture/udhcpc.script /usr/share/udhcpc/default.script
chmod +x /usr/share/udhcpc/default.script
[ -f /fixture/codex_dhcpd ] && cp /fixture/codex_dhcpd /fixture/codex_portal /data/codex/bin/ 2>/dev/null
[ -f /fixture/codex_dhcpd ] && chmod +x /data/codex/bin/codex_dhcpd /data/codex/bin/codex_portal

for m in $(cat /rescue/load.list); do
    case "$m" in
        mac80211_hwsim.ko) insmod "/rescue/$m" radios=3 ;;
        *) insmod "/rescue/$m" 2>/dev/null ;;
    esac
done
sleep 2
ifconfig lo 127.0.0.1 up

export USBPORT_PATH=/fixture:/bin:/sbin:/usr/bin
export PATH=/fixture:/bin:/sbin:/usr/bin
export USBPORT_LOG=/tmp/usb-port.log
export USBPORT_NETSYS=/sys/class/net
export USBPORT_WPA_CONF=/fixture/sta.conf
# The hub's supplicant is started by rcS.local with no -D and defaults to
# nl80211 there; the fixture binary needs it spelled out, so the port
# service's supplicant path is a wrapper that adds it (fixture scaffolding).
# (-s sends the log to syslog, which the guest has no reader for: the wrapper
# drops it and keeps -dd on stdout, into the port service's log file.)
printf '#!/bin/sh\nargs=""\nfor a in "$@"; do [ "$a" = -s ] || args="$args $a"; done\nexec /fixture/wpa_supplicant -Dnl80211 -dd $args\n' > /fixture/wpa_wrap.sh
chmod +x /fixture/wpa_wrap.sh
export USBPORT_WPA_SUPPLICANT=/fixture/wpa_wrap.sh
export USBPORT_NETMONITOR=/bin/true
export USBPORT_BUILTIN_MAC_FILE=/tmp/builtin_wifi_mac
export USBPORT_PROMOTING=/tmp/codex-usb-wifi-promoting
export USBPORT_WATCH_PID=/tmp/codex-usb-wifi-watch.pid
export USBPORT_STATE=/tmp/codex-usb-port.state
export USBPORT_WIFI_WAIT=4
export USBPORT_ASSOC_WAIT=30
export USBPORT_FALLBACK_DEBOUNCE=0
PORT="sh /fixture/usb_port_service.sh"

mac_of() { cat "/sys/class/net/$1/address" 2>/dev/null; }
sta_status() { /fixture/wpa_cli -i ath0 status 2>/dev/null; }

wait_completed() { # bounded wait for association on ath0
    n=0
    while [ "$n" -lt 30 ]; do
        sta_status | grep -q '^wpa_state=COMPLETED' && return 0
        n=$((n + 1)); sleep 1
    done
    return 1
}

# The built-in radio is ath0 (the real /init's rename); the dongle and the
# AP radio are parked under non-wlan names so the absent case comes first.
# Radio map: built-in wlan0 (phy0), AP wlan1 (phy1, the wifi3-proven pair),
# dongle wlan2 (phy2, parked as dong0 for the absent case, then wlan2: the
# product finds any non-built-in wlan*, as with mt76/rtw88 enumeration).
ip link set wlan0 name ath0
ip link set wlan2 name dong0
ip link set wlan1 name ap0
# dong0 stays down until it "appears" for the promote case: a real dongle's
# interface is down when the product service first sees it.
ifconfig ath0 up; ifconfig ap0 up
BUILTIN_MAC=$(mac_of ath0)
DONGLE_MAC=$(mac_of dong0)
echo "builtin=$BUILTIN_MAC dongle=$DONGLE_MAC"

# --- Case 1: dongle absent (timeout) leaves the built-in as ath0. ---
if $PORT wifi-promote; then
    echo "RESULT wifi5g_absent=NO promote-succeeded-without-dongle"
else
    sleep 2
    if [ "$(mac_of ath0)" = "$BUILTIN_MAC" ] && [ ! -e /sys/class/net/ath9 ] && pidof wpa_supplicant >/dev/null; then
        echo "RESULT wifi5g_absent=OK"
    else
        echo "RESULT wifi5g_absent=NO builtin-not-ath0"
    fi
fi
killall wpa_supplicant 2>/dev/null; sleep 1

# The AP the dongle (and later the built-in) joins, on the third radio.
# DHCP runs on the AP interface itself (the wifi3 recovery case's shape:
# broadcast DHCP completes there; only host-terminated unicast ARP does
# not, and this proof needs association + DHCP, not unicast traffic).
sed 's/interface wlan1/interface ap0/' /fixture/udhcpd.conf > /tmp/udhcpd-ap.conf
touch /tmp/udhcpd.leases
start_ap() {
    /fixture/wpa_ap_bin -Dnl80211 -dd -iap0 -c/fixture/ap.conf -P/var/run/wpa_ap.pid >/tmp/ap.log 2>&1 &
    n=0
    while [ "$n" -lt 10 ]; do
        /fixture/wpa_cli -p /var/run/wpa_ap -iap0 status 2>/dev/null | grep -q '^mode=AP' && break
        n=$((n + 1)); sleep 1
    done
    /fixture/wpa_cli -p /var/run/wpa_ap -iap0 status
    ifconfig ap0 192.0.2.1 netmask 255.255.255.0 up
    udhcpd -f /tmp/udhcpd-ap.conf &
    sleep 2
}

# --- Case 2: dongle present promotes to ath0; built-in stands by as ath9. ---
ip link set dong0 name wlan2
ifconfig wlan2 up
start_ap
# Probe from the built-in radio (still ath0 here): does any radio see the AP?
/fixture/wpa_supplicant -B -Dnl80211 -iath0 -c/fixture/probe.conf -P/tmp/probe.pid
sleep 1
/fixture/wpa_cli -p /var/run/wpa_probe -iath0 scan >/dev/null 2>&1
sleep 5
echo "probe scan_results from built-in ath0:"
/fixture/wpa_cli -p /var/run/wpa_probe -iath0 scan_results 2>/dev/null
kill "$(cat /tmp/probe.pid 2>/dev/null)" 2>/dev/null; sleep 1
if $PORT wifi-promote && [ "$(mac_of ath0)" = "$DONGLE_MAC" ] && [ "$(mac_of ath9)" = "$BUILTIN_MAC" ] \
   && wait_completed && grep -q '^ *ath0:' /proc/net/wireless; then
    sta_status
    echo "RESULT wifi5g_promote=OK"
else
    echo "RESULT wifi5g_promote=NO"
    sta_status; cat /tmp/usb-port.log; tail -n 40 /tmp/ap.log 2>/dev/null
fi

# --- Case 3: mid-run dongle removal triggers the fallback guard. ---
ip link set ath0 name wlan2 2>/dev/null # ath0 vanishes, as on an unplug
if $PORT wifi-fallback && [ "$(mac_of ath0)" = "$BUILTIN_MAC" ] && [ ! -e /sys/class/net/ath9 ] && wait_completed; then
    echo "RESULT wifi5g_fallback=OK"
else
    echo "RESULT wifi5g_fallback=NO"
    sta_status; cat /tmp/usb-port.log
fi

# --- Case 4: recovery AP on the built-in (ath9) while ath0 exists. ---
killall wpa_supplicant 2>/dev/null; sleep 1
$PORT wifi-promote || echo "re-promotion failed"
if [ -e /sys/class/net/ath9 ]; then
    RECOVERY_PATH=/bin:/sbin:/usr/bin RECOVERY_LOG=/tmp/recovery.log \
    RECOVERY_WPA_SUPPLICANT=/fixture/wpa_supplicant RECOVERY_SYS_NET=/sys/class/net \
    RECOVERY_BUILTIN_MAC_FILE=/tmp/builtin_wifi_mac \
        sh /fixture/recovery_ap.sh start
    suffix=$(echo "$BUILTIN_MAC" | tr -d ':' | cut -c7-12)
    # Poll for AP mode (bounded, like start_ap above): under emulation the
    # AP supplicant can take longer than a fixed sleep to come up, and a
    # single early check reports a spurious NO.
    n=0; ap_ok=0
    while [ "$n" -lt 20 ]; do
        if /fixture/wpa_cli -p /var/run/codex_wpa_ap -iath9 status 2>/dev/null | grep -q '^mode=AP' \
           && grep -q "ssid=\"Harmony-Recovery-$suffix\"" /var/run/codex-recovery-ap.conf; then
            ap_ok=1; break
        fi
        n=$((n + 1)); sleep 1
    done
    if [ "$ap_ok" = 1 ]; then
        echo "RESULT wifi5g_recovery=OK"
    else
        echo "RESULT wifi5g_recovery=NO"
        /fixture/wpa_cli -p /var/run/codex_wpa_ap -iath9 status 2>/dev/null
        ls /var/run/codex_wpa_ap 2>/dev/null; pidof wpa_supplicant
        cat /var/run/codex-recovery-ap.conf /tmp/recovery.log 2>/dev/null
    fi
else
    echo "RESULT wifi5g_recovery=NO no-ath9"
fi

echo "RESULT wifi5g_done=OK"
poweroff -f 2>/dev/null
while :; do sleep 3600; done
