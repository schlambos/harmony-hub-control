#!/bin/sh
# Guest init for the hub guest of qemu_test.sh ula (Matter step 1b, D13).
# The peer advertises a ULA prefix and a global prefix side by side by RA;
# the real offline_egress_guard.sh runs here on a 2 s tick, exactly as the
# monitor loop runs it on the hub. Proves: the ULA prefix is accepted and
# the ULA host reachable, the global prefix is never used and its host
# unreachable, link-local still works, and the IPv4 guard is unchanged.
# Every check prints RESULT <name>=OK|FAIL; RESULT ula_done is last.
export PATH=/bin
mount -t proc proc /proc
mount -t sysfs sysfs /sys
mount -t devtmpfs dev /dev
mkdir -p /data/codex /tmp/ula /var/run /var/volatile
ifconfig lo up 2>/dev/null || true

fail=0
result() { # name, 0 ok
  if [ "$2" = 0 ]; then echo "RESULT $1=OK"; else echo "RESULT $1=FAIL"; fail=1; fi
}

for _m in $(cat /fixture/modules/load.list); do
  insmod "/fixture/modules/$_m" >>/tmp/ula/insmod.log 2>&1 || echo "insmod $_m failed (see /tmp/ula/insmod.log)"
done

cp /fixture/offline_egress_guard.sh /data/codex/offline_egress_guard.sh && chmod 755 /data/codex/offline_egress_guard.sh

export GUARD_BLOCKER=/tmp/ula/blocker.conf
export GUARD_GATEWAY_STATE=/tmp/ula/gateway
export GUARD_LOG=/tmp/ula/guard.log
export GUARD_IP6="/bin/busybox ip"
export GUARD_USBETH_SERVICE=/nonexistent/usb_eth_service.sh
rm -f "$GUARD_BLOCKER" "$GUARD_GATEWAY_STATE"

_t=0
while [ "$_t" -lt 30 ]; do
  [ -d /sys/class/net/eth0 ] && break
  sleep 1; _t=$((_t + 1))
done
ifconfig eth0 up 2>/dev/null || ip link set eth0 up
_t=0
while [ "$_t" -lt 15 ]; do
  ip -6 addr show dev eth0 2>/dev/null | grep -q "inet6 fe80"
  [ $? = 0 ] && break
  sleep 1; _t=$((_t + 1))
done
ip -6 addr show dev eth0 | grep -q "inet6 fe80"; result linklocal_present $?

# The guard on its monitor tick, in the background, for the whole proof.
(while :; do /data/codex/offline_egress_guard.sh tick; sleep 2; done) > /tmp/ula/ticks.log 2>&1 &
echo "ticker pid $!"

# The peer's RAs (every 700 ms for 75 s) offer fd00:1111::/64 and
# 2001:db8:1::/64 plus a default route via fe80::2. Wait for the ULA SLAAC
# address: RAs are accepted, so ULA configuration lands. A global SLAAC
# address and default route can briefly exist between an RA and the next
# guard tick (the accepted pruning design); the sustained phase below,
# after the peer stops advertising, asserts the pruned state and that the
# global host is unreachable while ULA stays reachable.
_t=0
while [ "$_t" -lt 60 ]; do
  ip -6 addr show dev eth0 2>/dev/null | grep -q "inet6 fd00:1111:"
  [ $? = 0 ] && break
  sleep 1; _t=$((_t + 1))
done
sleep 8
echo "hub addrs (advertising phase):"; ip -6 addr show dev eth0
echo "hub routes (advertising phase):"; ip -6 route show; route -n; cat /tmp/ula/insmod.log 2>/dev/null; cat /tmp/ula/ticks.log

ip -6 addr show dev eth0 | grep -q "inet6 fd00:1111:"; result ula_slaac_accepted $?
[ "$(cat /proc/sys/net/ipv6/conf/eth0/accept_ra 2>/dev/null)" = 1 ]; result accept_ra_on $?
[ "$(cat /proc/sys/net/ipv6/conf/all/accept_ra 2>/dev/null)" = 1 ]; result accept_ra_all_on $?
ip -6 addr show dev eth0 | grep -q "inet6 fe80"; result linklocal_present_ula_phase $?

# Sustained phase: the peer stops advertising at ~75 s of its uptime;
# wait out its window plus margin, tick once more, then assert. No RA can
# arrive now, so absence is steady state rather than a race with the next advert.
while [ "$(sed -n 's/\..*//p' /proc/uptime)" -lt 90 ]; do sleep 2; done
sleep 3
/data/codex/offline_egress_guard.sh tick
sleep 2
/data/codex/offline_egress_guard.sh tick
echo "hub addrs (sustained phase):"; ip -6 addr show dev eth0
echo "hub routes (sustained phase):"; ip -6 route show; route -n

ip -6 addr show dev eth0 | grep -q "inet6 fd00:1111:"; result ula_addr_kept $?
ip -6 addr show dev eth0 | grep -q "2001:db8"; [ $? = 1 ]; result global_addr_absent $?
ip -6 route show | grep -q "^default"; [ $? = 1 ]; result v6_default_absent $?
ip -6 route show | grep -q "2001:db8"; [ $? = 1 ]; result global_route_absent $?
ip -6 route show | grep -q "fd00:1111::/64"; result ula_route_present $?
ip -6 addr show dev eth0 | grep -q "inet6 fe80"; result linklocal_kept $?

_out=$(ping6 -c 3 -W 2 fd00:1111::2 2>&1)
case "$_out" in *"bytes from"*) result ula_host_reachable 0 ;; *) echo "ping6 ula: $_out"; result ula_host_reachable 1 ;; esac

_out=$(ping6 -c 2 -W 2 2001:db8:1::2 2>&1)
case "$_out" in *"bytes from"*) echo "ping6 global: $_out"; result global_host_unreachable 1 ;; *) result global_host_unreachable 0 ;; esac

_out=$(ping6 -c 3 -W 2 "fe80::2%eth0" 2>&1)
case "$_out" in *"bytes from"*) result linklocal_reachable 0 ;; *) echo "ping6 ll: $_out"; result linklocal_reachable 1 ;; esac

# IPv4 guard unchanged: blocker on removes the v4 default route, the LAN
# peer stays reachable; blocker off restores the default over the gw.
ifconfig eth0 192.0.2.1 netmask 255.255.255.0 up
route add default gw 192.0.2.254 dev eth0 2>/dev/null
echo 1 > "$GUARD_BLOCKER"
/data/codex/offline_egress_guard.sh tick
echo "192.0.2.254" > "$GUARD_GATEWAY_STATE"
route -n | grep -q "^0.0.0.0"; [ $? = 1 ]; result ipv4_blocker_unchanged $?

echo "v4 routes with blocker on:"; route -n; ifconfig eth0
# LAN reachability at routing level (the guard's subject, as in
# matter_check.sh): the connected route survives the blocker. A data-plane
# v4 ping is not asserted over this cable: ARP never resolves across the
# QEMU socket segment in this rig (incomplete entries both ways; the
# peer's pcnet counts RX errors), while multicast ND carries every IPv6
# check above. On a real LAN the hub's IPv4 path is the unchanged guard's.
route -n | grep -q "^192.0.2.0"; result ipv4_lan_route_present $?

rm -f "$GUARD_BLOCKER"
route add default gw 192.0.2.254 dev eth0 2>/dev/null
/data/codex/offline_egress_guard.sh tick
route -n | grep -q "^0.0.0.0"; result ipv4_default_kept_blocker_off $?
echo "v4 routes:"; route -n; arp -n 2>/dev/null || cat /proc/net/arp

if [ "$fail" = 0 ]; then echo "RESULT ula_done=OK"; else echo "RESULT ula_done=FAIL"; fi
sync
poweroff -f
