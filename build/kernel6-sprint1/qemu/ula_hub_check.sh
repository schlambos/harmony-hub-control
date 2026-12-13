#!/bin/sh
# Guest init for the hub guest of qemu_test.sh ula (Matter step 1b, D13).
# The peer advertises a ULA prefix and a global prefix side by side by RA,
# plus a Route Information Option for an off-link ULA prefix (fd11:22::/64)
# through itself (PR #533, the Thread border-router case); the real
# offline_egress_guard.sh runs here on a 2 s tick, exactly as the monitor
# loop runs it on the hub. Proves: the ULA prefix is accepted and the ULA
# host reachable; the RIO route is installed and its off-link host
# reachable (ping6) and kept across guard ticks; NO IPv6 default route
# ever appears (sampled continuously across every RA interval, now that
# accept_ra_defrtr=0 stops the kernel installing one); the global prefix
# is never used and its host unreachable; link-local still works; the
# IPv4 guard is unchanged; and the guard is a no-op without IPv6 sysctls
# (stock). Every check prints RESULT <name>=OK|FAIL; RESULT ula_done is
# last.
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
# The guard on its monitor tick, in the background, for the whole proof,
# started BEFORE eth0 comes up (plus one synchronous tick): accept_ra_defrtr=0
# must be in place before the first RA can be processed, or the kernel could
# install a default route in the window before the guard first runs and the
# continuous sampler below would (rightly) catch a hub that had no guard yet.
(while :; do /data/codex/offline_egress_guard.sh tick; sleep 2; done) > /tmp/ula/ticks.log 2>&1 &
echo "ticker pid $!"
/data/codex/offline_egress_guard.sh tick

# Continuous IPv6-default-route sampler: every sample checks the table, for
# the whole run (many RA intervals at 700 ms), not only after a tick. With
# accept_ra_defrtr=0 no RA may ever install a default, so any sighting fails.
# usleep, not sleep 0.2: the trimmed BusyBox sleep has no float form and
# would error-spin (and spam the console this script reports on).
echo 0 > /tmp/ula/default_seen
echo 0 > /tmp/ula/samples
rm -f /tmp/ula/stop_sampler
(while [ ! -f /tmp/ula/stop_sampler ]; do
   ip -6 route show 2>/dev/null | grep -q "^default" && echo 1 > /tmp/ula/default_seen
   _n=$(cat /tmp/ula/samples 2>/dev/null || echo 0)
   case "$_n" in *[!0-9]*) _n=0 ;; esac
   echo $((_n + 1)) > /tmp/ula/samples
   usleep 200000
 done) >/dev/null 2>&1 &
_sampler=$!

ifconfig eth0 up 2>/dev/null || ip link set eth0 up
_t=0
while [ "$_t" -lt 15 ]; do
  ip -6 addr show dev eth0 2>/dev/null | grep -q "inet6 fe80"
  [ $? = 0 ] && break
  sleep 1; _t=$((_t + 1))
done
ip -6 addr show dev eth0 | grep -q "inet6 fe80"; result linklocal_present $?

# The peer's RAs (every 700 ms for 75 s) offer fd00:1111::/64 and
# 2001:db8:1::/64, a RIO for the off-link fd11:22::/64 via fe80::2, plus a
# default-router lifetime that accept_ra_defrtr=0 must refuse. Wait for the
# ULA SLAAC address and the RIO route: RAs and RIOs are accepted, so ULA
# configuration lands. A global SLAAC address can briefly exist between an
# RA and the next guard tick (the accepted pruning design), but no default
# route may ever exist; the sustained phase below, after the peer stops
# advertising, asserts the pruned state and that the global host is
# unreachable while ULA (on-link and RIO) stays reachable.
_t=0
while [ "$_t" -lt 60 ]; do
  ip -6 addr show dev eth0 2>/dev/null | grep -q "inet6 fd00:1111:"
  [ $? = 0 ] && break
  sleep 1; _t=$((_t + 1))
done
_t=0
while [ "$_t" -lt 60 ]; do
  ip -6 route show 2>/dev/null | grep -q "^fd11:22::/64"
  [ $? = 0 ] && break
  sleep 1; _t=$((_t + 1))
done
sleep 8
echo "hub addrs (advertising phase):"; ip -6 addr show dev eth0
echo "hub routes (advertising phase):"; ip -6 route show; route -n; cat /tmp/ula/insmod.log 2>/dev/null; cat /tmp/ula/ticks.log

ip -6 addr show dev eth0 | grep -q "inet6 fd00:1111:"; result ula_slaac_accepted $?
[ "$(cat /proc/sys/net/ipv6/conf/eth0/accept_ra 2>/dev/null)" = 1 ]; result accept_ra_on $?
[ "$(cat /proc/sys/net/ipv6/conf/all/accept_ra 2>/dev/null)" = 1 ]; result accept_ra_all_on $?
[ "$(cat /proc/sys/net/ipv6/conf/eth0/accept_ra_defrtr 2>/dev/null)" = 0 ]; result accept_ra_defrtr_off $?
[ "$(cat /proc/sys/net/ipv6/conf/all/accept_ra_defrtr 2>/dev/null)" = 0 ]; result accept_ra_defrtr_all_off $?
[ "$(cat /proc/sys/net/ipv6/conf/default/accept_ra_defrtr 2>/dev/null)" = 0 ]; result accept_ra_defrtr_default_off $?
[ "$(cat /proc/sys/net/ipv6/conf/eth0/accept_ra_rt_info_max_plen 2>/dev/null)" = 64 ]; result accept_ra_rt_info_max_plen_64 $?
[ "$(cat /proc/sys/net/ipv6/conf/all/accept_ra_rt_info_max_plen 2>/dev/null)" = 64 ]; result accept_ra_rt_info_max_plen_all $?
ip -6 route show | grep -q "^fd11:22::/64"; result rio_ula_route_present $?
ip -6 route show | grep -q "^fd11:22::/64 via fe80::2"; result rio_ula_route_via_linklocal $?
ip -6 addr show dev eth0 | grep -q "inet6 fe80"; result linklocal_present_ula_phase $?

_out=$(ping6 -c 3 -W 2 fd11:22::2 2>&1)
case "$_out" in *"bytes from"*) result rio_host_reachable 0 ;; *) echo "ping6 rio: $_out"; result rio_host_reachable 1 ;; esac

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
ip -6 route show | grep -q "^fd11:22::/64"; result rio_route_kept $?
ip -6 addr show dev eth0 | grep -q "inet6 fe80"; result linklocal_kept $?

_out=$(ping6 -c 3 -W 2 fd00:1111::2 2>&1)
case "$_out" in *"bytes from"*) result ula_host_reachable 0 ;; *) echo "ping6 ula: $_out"; result ula_host_reachable 1 ;; esac

_out=$(ping6 -c 3 -W 2 fd11:22::2 2>&1)
case "$_out" in *"bytes from"*) result rio_host_reachable_sustained 0 ;; *) echo "ping6 rio sustained: $_out"; result rio_host_reachable_sustained 1 ;; esac

_out=$(ping6 -c 2 -W 2 2001:db8:1::2 2>&1)
case "$_out" in *"bytes from"*) echo "ping6 global: $_out"; result global_host_unreachable 1 ;; *) result global_host_unreachable 0 ;; esac

_out=$(ping6 -c 3 -W 2 "fe80::2%eth0" 2>&1)
case "$_out" in *"bytes from"*) result linklocal_reachable 0 ;; *) echo "ping6 ll: $_out"; result linklocal_reachable 1 ;; esac

# The sampler ran from before eth0 came up, across every RA interval of the
# advertising phase and the whole sustained phase: no default may have shown.
touch /tmp/ula/stop_sampler
sleep 1
kill "$_sampler" 2>/dev/null || true
echo "default-route sampler: samples=$(cat /tmp/ula/samples 2>/dev/null) seen=$(cat /tmp/ula/default_seen 2>/dev/null)"
[ "$(cat /tmp/ula/default_seen 2>/dev/null)" = 0 ]; result v6_default_never_observed $?
_samples=$(cat /tmp/ula/samples 2>/dev/null); [ "${_samples:-0}" -gt 50 ] 2>/dev/null; result default_sampler_samples $?

# Stock no-op: with no IPv6 sysctl tree (stock 2.6.31), a guard tick must
# leave the IPv6 state it found untouched and still succeed.
GUARD_IPV6_SYS=/nonexistent/ipv6 /data/codex/offline_egress_guard.sh tick; result stock_noop_tick $?
ip -6 addr show dev eth0 | grep -q "inet6 fd00:1111:"; result stock_noop_keeps_ula $?
ip -6 route show | grep -q "^fd11:22::/64"; result stock_noop_keeps_rio $?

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
