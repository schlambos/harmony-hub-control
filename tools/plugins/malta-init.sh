#!/bin/sh
# PID 1 in a disposable big-endian MIPS guest. No NIC or hub files needed.
set -eu
bb=/bin/busybox
service=/fixture/plugin-service

low_ram=${LOW_RAM:-}
$bb mount -t proc proc /proc
$bb mount -t devtmpfs devtmpfs /dev
$bb mkdir -p /var/volatile /data
$bb ip link set lo up
if [ "$low_ram" = 1 ]; then
  result=0
  "$service" || result=$?
  test "$result" -eq 3
  $bb grep '^MemTotal:' /proc/meminfo
  echo 'RESULT ram_32m_refusal=OK'
  $bb poweroff -f
fi

expect() {
  expected=$1
  shift
  result=$("$service" "$@") || true
  case "$result" in
    *"$expected"*) echo "$* -> $result" ;;
    *) echo "Expected $expected from $*, got $result" >&2; exit 1 ;;
  esac
}

child_of() {
  for info in /proc/[0-9]*/status; do
    if $bb grep -q -E "^PPid:[[:space:]]+$1$" "$info"; then
      child=${info#/proc/}
      echo "${child%/status}"
      return
    fi
  done
}

record=/data/codex/plugins/registry/0
$bb mount -t tmpfs -o size=1500k tmpfs /data
$bb mkdir /data/codex
expect low_flash --install /fixture/valid.mpk
test ! -e "$record"
$bb umount /data
$bb mount -t tmpfs -o size=4m tmpfs /data
$bb mkdir -p /data/codex /data/resources
echo keep-me > /data/resources/MapList.json

expect bad_manifest --install /fixture/manifest-bad.mpk
expect wrong_architecture --install /fixture/architecture-bad.mpk
expect package_too_large --install /fixture/oversize.mpk
test ! -e "$record"
expect '"version":"1.0.0"' --inspect /fixture/valid.mpk
expect '"ok":true' --inspect /fixture/row-commands.mpk
expect '"ok":true' --install /fixture/valid.mpk
expect '"version":"1.0.0"' --list
first=$($bb cat "$record")
expect health_failed --install /fixture/no-hello.mpk
test "$($bb cat "$record")" = "$first"

"$service" --install /fixture/no-hello.mpk >/fixture/interrupted.log &
install_pid=$!
tries=0
while [ ! -f /data/codex/plugins/slots/example.dimmer/2/worker ] && [ "$tries" -lt 100 ]; do
  $bb usleep 10000
  tries=$((tries + 1))
done
test -f /data/codex/plugins/slots/example.dimmer/2/worker
kill -KILL "$install_pid"
wait "$install_pid" || true
test "$($bb cat "$record")" = "$first"

expect '"ok":true' --install /fixture/update.mpk
expect '"version":"1.0.1"' --list
expect '"ok":true' --rollback example.dimmer
expect '"version":"1.0.0"' --list

"$service" &
daemon_pid=$!
$bb sleep 1
supervisor_pid=$(child_of "$daemon_pid")
worker_pid=$(child_of "$supervisor_pid")
test -n "$supervisor_pid"
test -n "$worker_pid"
$bb grep '^MemTotal:' /proc/meminfo
for pid in "$daemon_pid" "$supervisor_pid" "$worker_pid"; do
  echo "PID $pid"
  if [ -r "/proc/$pid/smaps_rollup" ]; then
    $bb grep -E '^(Rss|Pss|Private_Clean|Private_Dirty):' "/proc/$pid/smaps_rollup"
  else
    $bb grep -E '^Vm(RSS|Data|Size):' "/proc/$pid/status"
  fi
done
expect '"ok":true' --remove example.dimmer
expect '"plugins":[]' --list
test ! -e "$record"
test "$($bb cat /data/resources/MapList.json)" = keep-me
kill "$daemon_pid"
wait "$daemon_pid"
echo 'RESULT plugin_packages=OK'
$bb poweroff -f
