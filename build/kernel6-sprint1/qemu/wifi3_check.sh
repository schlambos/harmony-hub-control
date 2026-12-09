#!/bin/sh
# Guest init for the WPA3/PMF hwsim test (qemu_test.sh test_wifi3). Runs as
# pid 1 from the external initramfs over the Malta kernel's embedded rescue
# modules. The AP (wlan1, wpa_supplicant AP mode) and the station (wlan0)
# both use the wolfSSL supplicant under test; station configs are byte-for-
# byte what the hub config writers emit (tools/wifi3-test pins those bytes).
# Every case must associate, take DHCP on 192.0.2.10 and pass traffic.
set -u

mount -t proc proc /proc 2>/dev/null
mount -t sysfs sysfs /sys 2>/dev/null
mount -t devtmpfs devtmpfs /dev 2>/dev/null
mkdir -p /var/run /tmp /fixture
chmod +x /fixture/wpa_supplicant /fixture/wpa_cli 2>/dev/null

for m in $(cat /rescue/load.list); do
    case "$m" in
        mac80211_hwsim.ko) insmod "/rescue/$m" radios=2 ;;
        *) insmod "/rescue/$m" 2>/dev/null ;;
    esac
done
sleep 2
ifconfig lo 127.0.0.1 up
ifconfig wlan0 up
ifconfig wlan1 up

stop_all() {
    for p in /var/run/wpa_sta.pid /var/run/wpa_ap.pid /var/run/udhcpd.pid /var/run/nc.pid; do
        if [ -f "$p" ]; then kill "$(cat "$p")" 2>/dev/null; rm -f "$p"; fi
    done
    sleep 1
    killall -9 wpa_supplicant udhcpd nc 2>/dev/null
    sleep 1
    brctl delif br0 wlan1 2>/dev/null
    brctl delbr br0 2>/dev/null
    ifconfig wlan0 0.0.0.0 down 2>/dev/null
    ifconfig wlan1 0.0.0.0 down 2>/dev/null
    ifconfig wlan0 up
    ifconfig wlan1 up
}

start_ap() {  # $1 ap config
    /fixture/wpa_supplicant -d -Dnl80211 -iwlan1 -c"$1" -P/var/run/wpa_ap.pid > /tmp/ap.log 2>&1 &
    sleep 1
    kill -0 "$(cat /var/run/wpa_ap.pid 2>/dev/null)" 2>/dev/null || return 1
    # The AP-mode switch resets the interface state, so configure bridging
    # only once the AP is actually up. The AP interface is bridged under
    # br0 and the host IP lives on the bridge (the standard AP topology):
    # with both hwsim radios in one kernel, frames terminated on the AP
    # interface itself never complete ARP, while bridged traffic does.
    n=0
    while [ "$n" -lt 10 ]; do
        /fixture/wpa_cli -p /var/run/wpa_ap -i wlan1 status 2>/dev/null | grep -q '^mode=AP' && break
        n=$((n + 1))
        sleep 1
    done
    brctl addbr br0 2>/dev/null
    brctl stp br0 off 2>/dev/null
    brctl addif br0 wlan1
    ifconfig br0 192.0.2.1 netmask 255.255.255.0 up
    ifconfig br0
    sed 's/interface wlan1/interface br0/' /fixture/udhcpd.conf > /tmp/udhcpd-br.conf
    udhcpd -f /tmp/udhcpd-br.conf &
    echo $! > /var/run/udhcpd.pid
    # Traffic listener: the station's post-association broadcast UDP token
    # must land here (see sta_case). One-shot beyond the first datagram.
    rm -f /tmp/ap-rx
    nc -u -l -p 7474 > /tmp/ap-rx 2>/tmp/ap-nc.err &
    echo $! > /var/run/nc.pid
    sleep 2
}

sta_status() {
    /fixture/wpa_cli -p /var/run/wpa_sta -i wlan0 status 2>/dev/null
}

# $1 case, $2 ap conf, $3 sta conf, $4 expected key_mgmt, $5 expected pmf (- = any)
sta_case() {
    echo "CASE $1 begin"
    stop_all
    if ! start_ap "$2"; then echo "RESULT wifi3_$1=NO ap-start"; cat /tmp/ap.log; return; fi
    /fixture/wpa_supplicant -d -Dnl80211 -iwlan0 -c"$3" -P/var/run/wpa_sta.pid > /tmp/sta.log 2>&1 &
    sleep 1
    if ! kill -0 "$(cat /var/run/wpa_sta.pid 2>/dev/null)" 2>/dev/null; then
        echo "RESULT wifi3_$1=NO sta-start"; cat /tmp/sta.log; return
    fi
    n=0
    while [ "$n" -lt 10 ]; do
        udhcpc -i wlan0 -n -q -t 3 -T 3 -s /fixture/udhcpc.script >/dev/null 2>&1 && break
        n=$((n + 1))
        sleep 2
    done
    if ! ifconfig wlan0 | grep -q 'inet addr:192.0.2.10'; then
        echo "RESULT wifi3_$1=NO no-dhcp"; sta_status; return
    fi
    n=0
    while [ "$n" -lt 15 ]; do
        sta_status | grep -q '^wpa_state=COMPLETED' && break
        n=$((n + 1))
        sleep 2
    done
    st=$(sta_status)
    echo "$st"
    echo "$st" | grep -q '^wpa_state=COMPLETED' || { echo "RESULT wifi3_$1=NO not-completed"; return; }
    echo "$st" | grep -q "^key_mgmt=$4\$" || { echo "RESULT wifi3_$1=NO keymgmt"; return; }
    echo "$st" | grep -q '^pairwise_cipher=CCMP' || { echo "RESULT wifi3_$1=NO cipher"; return; }
    if [ "$5" != "-" ]; then
        echo "$st" | grep -q "^pmf=$5\$" || { echo "RESULT wifi3_$1=NO pmf"; return; }
        echo "$st" | grep -q '^mgmt_group_cipher=BIP' || { echo "RESULT wifi3_$1=NO bip"; return; }
    fi
    # Traffic proof, station -> AP: a broadcast UDP token must be captured
    # by the AP-side listener. (AP -> station traffic is already proven by
    # the DHCP OFFER/ACK exchange above, which also configured the lease.)
    # Unicast ping is attempted as supporting evidence but not gated on:
    # with both hwsim radios in one kernel its ARP exchange does not
    # complete (measured during development: broadcast/GTK path works,
    # host-terminated unicast ARP does not), which is a property of this
    # single-kernel hwsim setup, not of the supplicant under test.
    iwconfig wlan0 power off 2>/dev/null
    echo "wifi3-sta-to-ap-$1" | nc -u -b -w1 192.0.2.255 7474
    sleep 2
    if ! grep -q "wifi3-sta-to-ap-$1" /tmp/ap-rx 2>/dev/null; then
        echo "RESULT wifi3_$1=NO traffic"
        cat /tmp/ap-nc.err 2>/dev/null
        cat /proc/net/dev
        echo "--- AP supplicant log tail ---"
        tail -n 20 /tmp/ap.log
        echo "--- STA supplicant log tail ---"
        tail -n 20 /tmp/sta.log
        return
    fi
    echo "traffic sta-to-ap: $(cat /tmp/ap-rx)"
    ping -c 2 -W 2 192.0.2.1 || true
    echo "RESULT wifi3_$1=OK"
}

sta_case wpa2 /fixture/ap-wpa2.conf /fixture/sta-wpa2.conf WPA2-PSK -
sta_case transition /fixture/ap-transition.conf /fixture/sta-transition.conf SAE 1
sta_case wpa3 /fixture/ap-wpa3.conf /fixture/sta-wpa3.conf SAE 2
sta_case wpa3hunting /fixture/ap-wpa3hunting.conf /fixture/sta-wpa3hunting.conf SAE 2

# Strict WPA3 must fail (not silently downgrade) against a WPA2-only AP.
echo "CASE strict begin"
stop_all
if start_ap /fixture/ap-wpa2.conf; then
    /fixture/wpa_supplicant -B -Dnl80211 -iwlan0 -c/fixture/sta-wpa3.conf -P/var/run/wpa_sta.pid
    sleep 25
    st=$(sta_status)
    echo "$st"
    if echo "$st" | grep -q '^wpa_state=COMPLETED'; then
        echo "RESULT wifi3_strict_refused=NO downgraded"
    else
        echo "RESULT wifi3_strict_refused=OK"
    fi
else
    echo "RESULT wifi3_strict_refused=NO ap-start"
fi

# Recovery hotspot, product shape (payload/scripts/recovery_ap.sh): open
# AP on channel 6 with codex_dhcpd + codex_portal. The fixture has no
# initramfs marker, so the portal must grey WPA3 out, refuse a WPA3 POST,
# and still save a legacy WPA2 network. Skipped when the fixture has no
# portal/dhcpd binaries (qemu_test.sh decides).
echo "CASE recovery begin"
if [ -x /fixture/codex_portal ] && [ -x /fixture/codex_dhcpd ]; then
    stop_all
    cat > /tmp/ap-recovery.conf <<'EOF'
ctrl_interface=/var/run/wpa_ap
network={
	ssid="Harmony-Recovery-abcdef"
	mode=2
	frequency=2437
	key_mgmt=NONE
}
EOF
    cat > /tmp/sta-recovery.conf <<'EOF'
ctrl_interface=/var/run/wpa_sta
ap_scan=1

network={
	ssid="Harmony-Recovery-abcdef"
	key_mgmt=NONE
}
EOF
    /fixture/wpa_supplicant -d -Dnl80211 -iwlan1 -c/tmp/ap-recovery.conf -P/var/run/wpa_ap.pid > /tmp/ap.log 2>&1 &
    sleep 1
    n=0
    while [ "$n" -lt 10 ]; do
        /fixture/wpa_cli -p /var/run/wpa_ap -i wlan1 status 2>/dev/null | grep -q '^mode=AP' && break
        n=$((n + 1))
        sleep 1
    done
    ifconfig wlan1 192.168.76.1 netmask 255.255.255.0 up
    /fixture/codex_dhcpd wlan1 192.168.76.1 192.168.76.100 192.168.76.150 > /tmp/dhcpd.log 2>&1 &
    echo $! > /var/run/udhcpd.pid
    # Portal HTTP assertions run over loopback: with both hwsim radios in
    # one kernel, unicast traffic to the AP's own IP never completes (the
    # same single-kernel hwsim ARP quirk as the ping cases), while on
    # hardware the portal binds the AP address exactly as recovery_ap.sh
    # starts it. Association + DHCP over the radio are proven above.
    /fixture/codex_portal 80 127.0.0.1 > /tmp/portal.log 2>&1 &
    echo $! > /var/run/nc.pid
    sleep 1
    /fixture/wpa_supplicant -d -Dnl80211 -iwlan0 -c/tmp/sta-recovery.conf -P/var/run/wpa_sta.pid > /tmp/sta.log 2>&1 &
    sleep 1
    n=0
    while [ "$n" -lt 10 ]; do
        udhcpc -i wlan0 -n -q -t 3 -T 3 -s /fixture/udhcpc.script >/dev/null 2>&1 && break
        n=$((n + 1))
        sleep 2
    done
    if ! ifconfig wlan0 | grep -q 'inet addr:192.168.76\.'; then
        echo "RESULT wifi3_recovery=NO no-dhcp"
    elif ! wget -q -O /tmp/page.html http://127.0.0.1/; then
        echo "RESULT wifi3_recovery=NO no-portal"
        cat /tmp/portal.log
        kill -0 "$(cat /var/run/nc.pid 2>/dev/null)" 2>/dev/null && echo "portal process alive" || echo "portal process DEAD"
        cat /proc/net/tcp
    elif ! grep -q 'Harmony Wi-Fi Recovery' /tmp/page.html || ! grep -q 'WPA3 needs the newer hub kernel' /tmp/page.html; then
        echo "RESULT wifi3_recovery=NO greyout"
        cat /tmp/page.html
    else
        body='ssid=RecTest&password=fixture-pass-1&security=wpa3'
        printf 'POST /wifi HTTP/1.1\r\nHost: hub\r\nContent-Length: %s\r\n\r\n%s' "${#body}" "$body" | nc -w2 127.0.0.1 80 > /tmp/post3.out 2>&1
        body='ssid=RecTest&password=fixture-pass-1&security=wpa2'
        printf 'POST /wifi HTTP/1.1\r\nHost: hub\r\nContent-Length: %s\r\n\r\n%s' "${#body}" "$body" | nc -w2 127.0.0.1 80 > /tmp/post2.out 2>&1
        sleep 1
        if ! grep -q '400' /tmp/post3.out || ! grep -q 'newer hub kernel' /tmp/post3.out; then
            echo "RESULT wifi3_recovery=NO wpa3-not-refused"; cat /tmp/post3.out
        elif ! grep -q '200' /tmp/post2.out; then
            echo "RESULT wifi3_recovery=NO wpa2-post"; cat /tmp/post2.out
        elif grep -q 'key_mgmt=WPA-PSK' /etc/wpa_supplicant.conf && ! grep -q 'SAE' /etc/wpa_supplicant.conf; then
            echo "RESULT wifi3_recovery=OK"
        else
            echo "RESULT wifi3_recovery=NO conf"; cat /etc/wpa_supplicant.conf
        fi
    fi
else
    echo "RESULT wifi3_recovery=SKIP"
fi

stop_all
echo "RESULT wifi3_done=OK"
poweroff -f 2>/dev/null
while :; do sleep 3600; done
