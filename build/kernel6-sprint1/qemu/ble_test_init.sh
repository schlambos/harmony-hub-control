#!/bin/sh
# /init of the QEMU BLE two-controller proof (qemu_test.sh ble, W7).
# Loads bluetooth.ko + hci_vhci.ko, lets vhci_peer create hci0 + hci1,
# brings hci0 up (kernel stack, untouched), starts codex_ble on hci1 via
# HCI_CHANNEL_USER, and drives its loopback HTTP API with busybox wget.
# Every check prints RESULT <name>=OK|FAIL; RESULT ble_done=OK is last.
export PATH=/bin
mount -t proc proc /proc
mount -t sysfs sys /sys
mount -t devtmpfs dev /dev
mkdir -p /tmp/ble /data/codex/ble
chmod 700 /data/codex/ble
ifconfig lo up 2>/dev/null || ip link set lo up 2>/dev/null

fail=0
result() { # name, 0 ok
  if [ "$2" = 0 ]; then echo "RESULT $1=OK"; else echo "RESULT $1=FAIL"; fail=1; fi
}

# bluetooth.ko + hci_vhci.ko plus their staged dependency closure, in
# load.list order (the QEMU module set built by build.sh malta).
for _m in $(cat /fixture/load.list); do
  case "$_m" in
    bluetooth.ko|hci_vhci.ko|rfkill.ko|ecc.ko|ecdh_generic.ko|cmac.ko|aes_generic.ko|ecb.ko|crypto_hash.ko|crypto_acompress.ko)
      insmod "/fixture/$_m" 2>/dev/null || echo "insmod $_m failed" ;;
  esac
done
[ -e /dev/vhci ] || mknod /dev/vhci c 10 137 2>/dev/null
[ -e /dev/vhci ] && echo "RESULT vhci_dev=OK" || result vhci_dev 1

/fixture/vhci_peer > /tmp/ble/peer.log 2>&1 &
PEER_PID=$!
_t=0
while [ "$_t" -lt 30 ]; do
  grep -q PEER_READY /tmp/ble/peer.log 2>/dev/null && break
  sleep 1; _t=$((_t + 1))
done
grep -q "RESULT aes_selftest=OK" /tmp/ble/peer.log; result aes_selftest $?
grep -q "RESULT vhci_hci0=OK" /tmp/ble/peer.log; result vhci_hci0 $?
grep -q "RESULT vhci_hci1=OK" /tmp/ble/peer.log; result vhci_hci1 $?
grep -q "RESULT hci0_up=OK" /tmp/ble/peer.log; result hci0_up $?
[ -e /sys/class/bluetooth/hci0 ] && [ -e /sys/class/bluetooth/hci1 ]
result two_controllers $?

# codex_ble claims ONLY hci1 (default --device 1; hci0 stays kernel-owned).
/fixture/codex_ble --device 1 --port 8098 --bonds /data/codex/ble/bonds.tsv \
  > /tmp/ble/codex_ble.log 2>&1 &
BLE_PID=$!
_t=0
STATUS=""
while [ "$_t" -lt 30 ]; do
  STATUS=$(wget -q -O - http://127.0.0.1:8098/status 2>/dev/null) && break
  sleep 1; _t=$((_t + 1))
done
echo "status: $STATUS"
case "$STATUS" in
  *'"bound":true'*) result status_bound 0 ;;
  *) result status_bound 1 ;;
esac
# hci0 still present and unaffected after the HCI_CHANNEL_USER claim.
[ -e /sys/class/bluetooth/hci0 ]; result hci0_unaffected $?

# Scan: the peer reports a fake advertiser "VHCI-TV" once scanning starts.
SCAN=$(wget -q -O - "http://127.0.0.1:8098/scan?secs=3&active=1" 2>/dev/null)
echo "scan: $SCAN"
case "$SCAN" in
  *VHCI-TV*) result scan_fake_tv 0 ;;
  *) result scan_fake_tv 1 ;;
esac

# Pair (bond) with the fake device, then check the persisted bond store.
wget -q -O - --post-data '{"address":"22:33:44:55:66:77","addrType":1}' \
  http://127.0.0.1:8098/pair > /tmp/ble/pair.out 2>&1
sleep 3
BONDS=$(wget -q -O - http://127.0.0.1:8098/bonds 2>/dev/null)
echo "bonds: $BONDS"
case "$BONDS" in
  *22:33:44:55:66:77*) result bonds_listed 0 ;;
  *) result bonds_listed 1 ;;
esac
[ -f /data/codex/ble/bonds.tsv ]; result bonds_file $?
_mode=$(stat -c %a /data/codex/ble/bonds.tsv 2>/dev/null || echo none)
[ "$_mode" = 600 ]; result bonds_mode_600 $?

# GATT round-trip against the peer's Battery service (handle 3 -> 0x64).
wget -q -O - "http://127.0.0.1:8098/gatt/services?conn=64" > /tmp/ble/gattsvc.out 2>&1
echo "gatt services: $(cat /tmp/ble/gattsvc.out)"
case "$(cat /tmp/ble/gattsvc.out)" in
  *180f*) result gatt_services 0 ;;
  *) result gatt_services 1 ;;
esac
GR=$(wget -q -O - --post-data '{"conn":64,"handle":3}' \
  http://127.0.0.1:8098/gatt/read 2>/dev/null)
echo "gatt read: $GR"
case "$GR" in
  *'"value":"64"'*) result gatt_read 0 ;;
  *) result gatt_read 1 ;;
esac

# HOGP: advertise, peer pairs (legacy), reads the report map, subscribes,
# then a key press must arrive as a keyboard notification at the peer.
wget -q -O - --post-data '{}' http://127.0.0.1:8098/hogp/start > /dev/null 2>&1
_t=0
while [ "$_t" -lt 30 ]; do
  grep -q "RESULT hogp_subscribed=OK" /tmp/ble/peer.log 2>/dev/null && break
  sleep 1; _t=$((_t + 1))
done
grep -q "RESULT hogp_pairing=OK" /tmp/ble/peer.log; result hogp_pairing $?
grep -q "RESULT hogp_report_map=OK" /tmp/ble/peer.log; result hogp_report_map $?
grep -q "RESULT hogp_subscribed=OK" /tmp/ble/peer.log; result hogp_subscribed $?
wget -q -O - --post-data '{"key":"Select"}' \
  http://127.0.0.1:8098/hogp/key > /dev/null 2>&1
sleep 2
grep -q "RESULT hogp_notify=OK" /tmp/ble/peer.log; result hogp_notify $?

# Engine ingress stays fast: /cmd answers queued at once.
wget -q -O - --post-data '{"device":"ble1","command":"Select"}' \
  http://127.0.0.1:8098/cmd > /tmp/ble/cmd.out 2>&1
grep -q '"queued":true' /tmp/ble/cmd.out; result cmd_fast_reply $?

kill $BLE_PID $PEER_PID 2>/dev/null
echo "--- peer log"; cat /tmp/ble/peer.log
echo "--- codex_ble log"; cat /tmp/ble/codex_ble.log
echo
[ "$fail" = 0 ] && echo "RESULT ble_done=OK" || echo "RESULT ble_done=FAIL"
sync
poweroff -f
