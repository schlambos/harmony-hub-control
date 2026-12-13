#!/bin/sh
# Guest init for the peer/router guest of qemu_test.sh ula (Matter step 1b):
# a LAN neighbour holding a fixed link-local (fe80::2), ULA (fd00:1111::2)
# and global (2001:db8:1::2) address plus an IPv4 LAN address, advertising
# the ULA and global prefixes by RA (ra_sender) from fe80::2. It also holds
# fd11:22::2, a host in an OFF-LINK ULA prefix it advertises by Route
# Information Option (PR #533): the hub can reach it only through the RIO
# route via fe80::2, as a Thread device behind a border router. It just
# answers neighbour solicitation and echo requests like any LAN host.
export PATH=/bin
mount -t proc proc /proc
mount -t sysfs sysfs /sys
mount -t devtmpfs dev /dev
mkdir -p /tmp/ula
ifconfig lo up 2>/dev/null || true

for _m in $(cat /fixture/modules/load.list); do
  insmod "/fixture/modules/$_m" >>/tmp/ula/insmod.log 2>&1 || echo "insmod $_m failed (see /tmp/ula/insmod.log)"
done

_t=0
while [ "$_t" -lt 30 ]; do
  [ -d /sys/class/net/eth0 ] && break
  sleep 1; _t=$((_t + 1))
done
ifconfig eth0 up 2>/dev/null || ip link set eth0 up
ip -6 addr add fe80::2/64 dev eth0
ip -6 addr add fd00:1111::2/64 dev eth0
ip -6 addr add fd11:22::2/64 dev eth0
ip -6 addr add 2001:db8:1::2/64 dev eth0
ifconfig eth0 192.0.2.2 netmask 255.255.255.0 up
echo 0 > /proc/sys/net/ipv6/conf/eth0/accept_ra 2>/dev/null || true
echo "peer addrs:"; ip -6 addr show dev eth0; ifconfig eth0

# Advertise for 75 s, then stop: the hub's sustained phase runs after the
# last RA, with no new advertisements arriving while it asserts.
sleep 2
/fixture/ra_sender eth0 fe80::2 75 > /tmp/ula/ra.log 2>&1 &
echo "RESULT peer_ready=OK"
sleep 240
sync
poweroff -f
