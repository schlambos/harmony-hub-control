#!/bin/sh
# Guest init for qemu_test.sh matter (Matter step 1 plumbing gates).
# Runs on the Malta test kernel (IPv6=y, SWAP=y, zram=m, USB storage built in,
# pcnet32) with 64 MiB of RAM, like the hub. /fixture/mode is "full" (USB disk
# attached, all phases) or "missing-drive" (no disk: bounded wait, hub goes on).
# Every check prints RESULT <name>=OK|FAIL; RESULT matter_done is last.
export PATH=/bin
mount -t proc proc /proc
mount -t sysfs sysfs /sys
mount -t devtmpfs dev /dev
mkdir -p /data/codex/bin /tmp/matter /var/run /var/volatile /mnt/usb /mnt/matter
echo "uname-r: $(uname -r 2>/dev/null)"

fail=0
result() { # name, 0 ok
  if [ "$2" = 0 ]; then echo "RESULT $1=OK"; else echo "RESULT $1=FAIL"; fail=1; fi
}
meminfo() { grep "^$1" /proc/meminfo | awk '{ print $2 }'; }
oom_count() { dmesg | grep -c "Out of memory" || true; }

ifconfig lo up 2>/dev/null || true

cp /fixture/matter_usb.sh /data/codex/matter_usb.sh && chmod 755 /data/codex/matter_usb.sh
cp /fixture/offline_egress_guard.sh /data/codex/offline_egress_guard.sh && chmod 755 /data/codex/offline_egress_guard.sh
cp /fixture/usb_port_service.sh /data/codex/usb_port_service.sh && chmod 755 /data/codex/usb_port_service.sh
cp /fixture/expected.sha256 /data/codex/matter-pack.sha256
mode=$(cat /fixture/mode 2>/dev/null || echo full)

# zram stack from the Malta module fixture, in load.list (dependency) order.
for _m in $(cat /fixture/modules/load.list); do
  insmod "/fixture/modules/$_m" >>/tmp/matter/insmod.log 2>&1 || echo "insmod $_m failed (see /tmp/matter/insmod.log)"
done

# --- zram alone -------------------------------------------------------------
oom0=$(oom_count)
sleep 1
/data/codex/matter_usb.sh zram
grep -q "^/dev/zram0 " /proc/swaps; result zram_active $?
awk '$1 == "/dev/zram0" && $5 == 100 { ok=1 } END { exit !ok }' /proc/swaps; result zram_priority100 $?
grep -q "\[lz4\]" /sys/block/zram0/comp_algorithm 2>/dev/null; result zram_lz4 $?
_swap_total=$(meminfo SwapTotal:)
echo "RESULT zram_swaptotal_kb=$_swap_total"
[ "${_swap_total:-0}" -ge 10000 ] 2>/dev/null; result zram_swaptotal $?

# Memory spike replay, sized from MemAvailable so the overflow lands on swap
# entries (zram alone phase: ~6 MiB past available RAM, inside its 10 MiB;
# with USB swap: ~28 MiB past, inside its 64 MiB). A baseline holder plus a
# spike allocation, like the review's Malta test on a 64 MiB guest.
spike() { # $1 overflow MiB, $2 result-name prefix
  _avail_mb=$(( $(meminfo MemAvailable:) / 1024 ))
  _base_mb=$(( _avail_mb / 3 ))
  _spike_mb=$(( _avail_mb + $1 - _base_mb ))
  echo "spike $2: avail=${_avail_mb}MiB base=${_base_mb}MiB spike=${_spike_mb}MiB overflow=$1MiB"
  _oom_before=$(oom_count)
  /fixture/memhog "$_base_mb" 60 > "/tmp/matter/hog-$2-base.log" 2>&1 &
  _bp=$!
  _t=0
  while [ "$_t" -lt 60 ]; do
    grep -q MEMHOG_READY "/tmp/matter/hog-$2-base.log" 2>/dev/null && break
    sleep 1; _t=$((_t + 1))
  done
  /fixture/memhog "$_spike_mb" 3 > "/tmp/matter/hog-$2.log" 2>&1
  result "$2" $?
  kill "$_bp" 2>/dev/null; wait "$_bp" 2>/dev/null
  [ "$(oom_count)" = "$_oom_before" ]; result "${2}_no_oom" $?
  sleep 2
}
spike 6 spike_zram_only

# --- IPv6 egress (link-local + ULA only; IPv4 guard unchanged) --------------
export GUARD_BLOCKER=/tmp/matter/blocker.conf
export GUARD_GATEWAY_STATE=/tmp/matter/gateway
export GUARD_LOG=/tmp/matter/guard.log
export GUARD_IP6="/bin/busybox ip"
export GUARD_USBETH_SERVICE=/nonexistent/usb_eth_service.sh
rm -f "$GUARD_BLOCKER" "$GUARD_GATEWAY_STATE"

ifconfig eth0 up 2>/dev/null || ip link set eth0 up
_t=0
while [ "$_t" -lt 10 ]; do
  ip -6 addr show dev eth0 2>/dev/null | grep -q "inet6 fe80"
  [ $? = 0 ] && break
  sleep 1; _t=$((_t + 1))
done
ip -6 addr show dev eth0 | grep -q "inet6 fe80"; result linklocal_present $?

# A global address, a ULA, a global route, a ULA route and a v6 default
# route: the ways IPv6 could walk around the IPv4-only cloud blocker, plus
# the ULA state a Thread border router is allowed to create (D13).
ip -6 addr add 2001:db8:1::1/64 dev eth0
ip -6 addr add fd00:1::1/64 dev eth0
ip -6 route add 2001:db8:2::/64 via fe80::1 dev eth0 2>/dev/null || ip -6 route add 2001:db8:2::/64 dev eth0
ip -6 route add fd00:9::/64 via fe80::1 dev eth0
ip -6 route add default via fe80::1 dev eth0
ifconfig eth0 192.0.2.1 netmask 255.255.255.0 up
route add default gw 192.0.2.254 dev eth0
echo "before tick:"; ip -6 addr show dev eth0; ip -6 route show; route -n

/data/codex/offline_egress_guard.sh tick
echo "after tick:"; ip -6 addr show dev eth0; ip -6 route show; route -n

ip -6 addr show dev eth0 | grep -q "2001:db8"; [ $? = 1 ]; result global_addr_removed $?
ip -6 addr show dev eth0 | grep -q "inet6 fd00:1::1"; result ula_addr_kept $?
ip -6 route show | grep -q "^default"; [ $? = 1 ]; result v6_default_removed $?
ip -6 route show | grep -q "2001:db8"; [ $? = 1 ]; result v6_global_route_removed $?
ip -6 route show | grep -q "fd00:9::"; result ula_route_kept $?
ip -6 route show | grep -q "^fe80"; result v6_linklocal_route_kept $?
ip -6 addr show dev eth0 | grep -q "inet6 fe80"; result linklocal_allowed $?
route -n | grep -q "^0.0.0.0"; result ipv4_default_kept_blocker_off $?
[ "$(cat /proc/sys/net/ipv6/conf/eth0/accept_ra 2>/dev/null)" = 1 ]; result accept_ra_accepted $?
[ "$(cat /proc/sys/net/ipv6/conf/eth0/accept_ra_defrtr 2>/dev/null)" = 0 ]; result accept_ra_defrtr_off $?
[ "$(cat /proc/sys/net/ipv6/conf/eth0/accept_ra_rt_info_max_plen 2>/dev/null)" = 64 ]; result accept_ra_rt_info_max_plen_64 $?

# An interface brought up after the guard ran must still form link-local.
ifconfig eth0 down; sleep 1; ifconfig eth0 up; sleep 2
ip -6 addr show dev eth0 | grep -q "inet6 fe80"; result linklocal_after_reup $?

# IPv4 guard unchanged: with the blocker on, the v4 default route goes.
ifconfig eth0 192.0.2.1 netmask 255.255.255.0 up
route add default gw 192.0.2.254 dev eth0 2>/dev/null
echo 1 > "$GUARD_BLOCKER"
/data/codex/offline_egress_guard.sh tick
route -n | grep -q "^0.0.0.0"; [ $? = 1 ]; result ipv4_blocker_unchanged $?
rm -f "$GUARD_BLOCKER"

# --- USB pack ---------------------------------------------------------------
if [ "$mode" = missing-drive ]; then
  _t0=$(cat /proc/uptime | cut -d. -f1)
  MATTER_WAIT_SECONDS=3 /data/codex/matter_usb.sh boot
  _t1=$(cat /proc/uptime | cut -d. -f1)
  grep -q "no USB data partition within 3s" /var/volatile/codex-init.log; result missing_drive_logged $?
  grep -q "^/dev/zram0 " /proc/swaps; result missing_drive_zram_stays $?
  grep -q " /mnt/matter " /proc/mounts; [ $? = 1 ]; result missing_drive_not_mounted $?
  if [ "$fail" = 0 ]; then echo "RESULT matter_done=OK"; else echo "RESULT matter_done=FAIL"; fi
  sync; poweroff -f
fi

# Late drive: unbind the USB mass-storage device, start the bounded boot wait,
# then bind it back a few seconds later. The wait must still find it.
_dev=""
for _d in /sys/bus/usb/devices/[0-9]*-[0-9]*; do
  [ -e "$_d" ] || continue
  case "$_d" in *:*) continue ;; esac
  _dev=${_d##*/}
  break
done
if [ -n "$_dev" ]; then
  echo "$_dev" > /sys/bus/usb/drivers/usb/unbind 2>/dev/null
  sleep 2
  [ ! -b /dev/sda1 ]; result late_device_absent $?
  /data/codex/matter_usb.sh boot > /tmp/matter/boot.log 2>&1 &
  sleep 3
  echo "$_dev" > /sys/bus/usb/drivers/usb/bind 2>/dev/null
  result late_device_rebound $?
else
  result late_device_absent 1
  /data/codex/matter_usb.sh boot
fi

_t=0
while [ "$_t" -lt 40 ]; do
  grep -q " /mnt/matter " /proc/mounts && break
  sleep 1; _t=$((_t + 1))
done
grep -q " /mnt/matter " /proc/mounts; result pack_good_mounted $?
grep -q " /mnt/usb " /proc/mounts; result usb_data_mounted $?
grep " /mnt/usb " /proc/mounts
grep " /mnt/usb " /proc/mounts | grep -q "noexec" && grep " /mnt/usb " /proc/mounts | grep -q "nosuid" && grep " /mnt/usb " /proc/mounts | grep -q "nodev"
result usb_data_noexec $?
grep " /mnt/matter " /proc/mounts | grep -qv "noexec"; result pack_mount_executable $?
head -c 64 /mnt/matter/matter-bridge > /dev/null 2>&1; result pack_readable $?
/mnt/usb/matter/probe.sh > /dev/null 2>&1; [ $? != 0 ]; result usb_data_exec_denied $?
grep -q "usb-port:" /var/volatile/codex-init.log; result usbport_load_attempted $?
awk '$1 ~ /sd[a-z][0-9]*/ && $5 == 10 { ok=1 } END { exit !ok }' /proc/swaps; result usb_swap_priority10 $?
_swap_total=$(meminfo SwapTotal:)
echo "RESULT swap_total_with_usb_kb=$_swap_total"
[ "${_swap_total:-0}" -ge 70000 ] 2>/dev/null; result usb_swap_total $?
/data/codex/matter_usb.sh status | grep -q '"pack_mounted":true'; result status_api $?

# Bigger spike, now with USB swap behind zram.
spike 28 spike_zram_plus_usb

# Safe eject: hook stopped (none in step 1), pack unmounted, USB swap off,
# drive unmounted; zram stays.
_out=$(/data/codex/matter_usb.sh eject)
echo "eject: $_out"
case "$_out" in *'"ok":true'*) result safe_eject 0 ;; *) result safe_eject 1 ;; esac
grep -q " /mnt/matter " /proc/mounts; [ $? = 1 ]; result eject_pack_unmounted $?
grep -q " /mnt/usb " /proc/mounts; [ $? = 1 ]; result eject_data_unmounted $?
awk '$1 ~ /sd[a-z][0-9]*/ { f=1 } END { exit !f }' /proc/swaps; [ $? = 1 ]; result eject_usb_swap_off $?
grep -q "^/dev/zram0 " /proc/swaps; result eject_zram_stays $?

# Corrupt pack: refused, nothing mounted, one log line, hub (guest) carries on.
mount -t ext4 /dev/sda1 /mnt/usb
# No conv=notrunc: the slim BusyBox dd has FEATURE_DD_IBS_OBS off and rejects
# conv= (usage, exit 1, nothing written - the pack then verifies and this
# section fails). Plain seek still corrupts the file (truncates, then writes
# at offset 1000), which is all the SHA-256 refusal below needs.
printf 'CORRUPTCORRUPT12' | dd of=/mnt/usb/matter/matter-bridge.sqfs bs=1 seek=1000 2>/dev/null
umount /mnt/usb
/data/codex/matter_usb.sh start
grep -q "SHA-256 mismatch" /var/volatile/codex-init.log; result corrupt_logged $?
grep -q " /mnt/matter " /proc/mounts; [ $? = 1 ]; result corrupt_not_mounted $?

# Missing pack file: same refusal.
mount -t ext4 /dev/sda1 /mnt/usb
rm -f /mnt/usb/matter/matter-bridge.sqfs
umount /mnt/usb
/data/codex/matter_usb.sh start
grep -q "is missing on the USB data partition" /var/volatile/codex-init.log; result missing_pack_logged $?
grep -q " /mnt/matter " /proc/mounts; [ $? = 1 ]; result missing_pack_not_mounted $?

# Restored good pack mounts again, then a final clean eject.
mount -t ext4 /dev/sda1 /mnt/usb
cp /fixture/good.sqfs /mnt/usb/matter/matter-bridge.sqfs
umount /mnt/usb
/data/codex/matter_usb.sh start
grep -q " /mnt/matter " /proc/mounts; result pack_restored_mounted $?
/data/codex/matter_usb.sh eject > /dev/null
grep -q " /mnt/matter " /proc/mounts; [ $? = 1 ]; result final_eject $?

[ "$(oom_count)" = 0 ]; result no_oom_anywhere $?
echo "--- insmod log"; cat /tmp/matter/insmod.log 2>/dev/null
echo "--- boot log"; cat /tmp/matter/boot.log 2>/dev/null
echo "--- matter log"; cat /var/volatile/codex-init.log
if [ "$fail" = 0 ]; then echo "RESULT matter_done=OK"; else echo "RESULT matter_done=FAIL"; fi
sync
poweroff -f
