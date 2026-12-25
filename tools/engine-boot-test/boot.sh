#!/bin/sh
# Runs inside the engine-boot-test container (started by run.sh). Starts the
# hub's stock Lua engine from a chroot of the stock firmware with this
# repository's Lua installed where the installer puts it, then checks that the
# engine comes up and answers.
#
# Mounts (all read-only except /out):
#   /rootfs  the stock firmware root filesystem (never in the repo)
#   /src     netservicestarter.lua, codexactivity.lua, codexmqtt.lua, codex_hbus
#   /seed    the contents of the hub's /data
#   /out     engine.log, hbus.log and the verdict
#
# Everything the engine runs is confined to fresh user, mount, PID and network
# namespaces: the stock engine runs rmmod/insmod/mount at startup and can call
# reboot, none of which can reach the host from there. On Linux 6.7+ the MIPS
# binfmt_misc registration lives in the same user namespace and disappears with
# it; on older kernels it uses an existing host F-flag registration.
set -u

READY_TIMEOUT=${READY_TIMEOUT:-90}
SETTLE_SECONDS=${SETTLE_SECONDS:-6}
HUB=/hub

rm -rf "$HUB"
mkdir "$HUB"
cp -a /rootfs/. "$HUB"/ 2>/dev/null
for dir in data/resources data/codex/bin pkg/codexactivity pkg/codexmqtt pkg/haautomation cache \
    var/volatile/tmp var/volatile/run var/volatile/log var/volatile/cache proc sys dev; do
  mkdir -p "$HUB/$dir"
done
cp -a /seed/. "$HUB"/data/

# The installer's layout (install_webui.py).
cp /src/netservicestarter.lua "$HUB"/opt/luaworks/tasks/connectserver/netservicestarter.lua
cp /src/codexactivity.lua "$HUB"/pkg/codexactivity/codexactivity.lua
cp /src/codexmqtt.lua "$HUB"/pkg/codexmqtt/codexmqtt.lua
cp /src/haautomation.lua "$HUB"/pkg/haautomation/haautomation.lua
# A stored background fixture for the remote-image probe. A real 240x320
# 8-bit RGBA PNG, over the 8 KiB read chunk, so the handler has to yield
# between chunks (#463). The index marks it as an image, as
# codexactivity CommitRemoteBackground does.
if [ -f /seed/bg_engineboot.png ]; then
  cp /seed/bg_engineboot.png "$HUB"/data/resources/bg_engineboot.png
fi
printf '{"plugin":"codexactivity"}\n' > "$HUB"/pkg/codexactivity/manifest.json
printf '{"plugin":"codexmqtt"}\n' > "$HUB"/pkg/codexmqtt/manifest.json
printf '{"plugin":"haautomation"}\n' > "$HUB"/pkg/haautomation/manifest.json
cp /src/codex_hbus "$HUB"/data/codex/bin/codex_hbus
chmod 755 "$HUB"/data/codex/bin/codex_hbus
if [ "${WEBUI:-0}" = 1 ]; then
  cp /src/codex_webui "$HUB"/data/codex/bin/codex_webui
  chmod 755 "$HUB"/data/codex/bin/codex_webui
  cp /src/codex_hbus "$HUB"/data/codex/bin/codex_hbus.real
  chmod 755 "$HUB"/data/codex/bin/codex_hbus.real
fi

if [ "${MODE2:-0}" = 1 ]; then
  # The repair asks the hub to restart. The restart is a script that notes the
  # call, so the run can count it and the engine is not taken down by it.
  mkdir -p "$HUB"/sbin
  rm -f "$HUB"/sbin/reboot
  printf '#!/bin/sh\necho restart >> /data/codex/reboot-called\n' > "$HUB"/sbin/reboot
  chmod 755 "$HUB"/sbin/reboot
fi

export READY_TIMEOUT SETTLE_SECONDS HUB WEBUI BASELINE FW203 WEDGE WEDGE_PROBE_SECONDS CLOUD REMOTE_IMAGE MODE2 ROUTE_CHECKS
exec unshare --user --map-root-user --mount --pid --net --fork sh -c '
fail() { echo "FAIL $*" >> /out/verdict; }

if mount -t binfmt_misc binfmt_misc /proc/sys/fs/binfmt_misc 2>/dev/null; then
  # ELF, 32-bit, big-endian, MIPS; the OS ABI and ABI version bytes are ignored
  # (the firmware binaries and our musl ones differ there).
  printf "%s" ":qemu-mips:M::\x7fELF\x01\x02\x01\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x02\x00\x08:\xff\xff\xff\xff\xff\xff\xff\x00\x00\xff\xff\xff\xff\xff\xff\xff\xff\xfe\xff\xff:/usr/bin/qemu-mips-static:F" \
    > /proc/sys/fs/binfmt_misc/register || { echo "cannot register qemu-mips" >&2; exit 91; }
elif chroot "$HUB" /bin/sh -c "exit 0" >/dev/null 2>&1; then
  : # Host binfmt_misc (F flag) handles MIPS binaries inside the chroot.
else
  echo "cannot mount a private binfmt_misc (needs Linux 6.7 or newer) and no working host qemu-mips binfmt_misc entry is available" >&2
  exit 90
fi

# A network of our own: loopback and one address, nothing routed anywhere.
# netservicestarter starts the network services on the first non-loopback
# address, as it does on a hub when Wi-Fi comes up.
ip link set lo up
ip link add eth0 type veth peer name eth0p || { echo "cannot create a veth pair" >&2; exit 92; }
ip addr add 192.168.77.2/24 dev eth0
ip link set eth0 up
ip link set eth0p up
# A default route, as on a hub: the stock SSDP task needs one to join its
# multicast group. Nothing answers at the gateway.
ip route add default via 192.168.77.1 dev eth0
if [ "${ROUTE_CHECKS:-0}" = 1 ]; then
  # Show PIDs from this namespace so nsenter can address the client below.
  mount -t proc proc /proc
  # Put the client in its own network namespace. Otherwise both veth addresses
  # are local to one stack and HTTP could answer over loopback without using
  # the hub routing table at all.
  rm -f /out/route-client.pid
  unshare --net --fork sh -c "echo \$\$ > /out/route-client.pid; exec sleep 300" &
  _wait=0
  while [ ! -s /out/route-client.pid ] && [ "$_wait" -lt 100 ]; do
    sleep 0.1
    _wait=$((_wait + 1))
  done
  [ -s /out/route-client.pid ] || { echo "cannot start the route client namespace" >&2; exit 93; }
  CLIENT_PID=$(cat /out/route-client.pid)
  ip link set eth0p netns "$CLIENT_PID" || { echo "cannot move the route client veth" >&2; exit 94; }
  nsenter -t "$CLIENT_PID" -n ip link set lo up
  nsenter -t "$CLIENT_PID" -n ip link set eth0p up
  nsenter -t "$CLIENT_PID" -n ip addr add 192.168.77.1/24 dev eth0p
  for _source in 192.168.77.50 203.0.113.10 100.128.0.10 100.64.0.10; do
    nsenter -t "$CLIENT_PID" -n ip addr add "$_source/32" dev eth0p || exit 95
  done
  export ROUTE_CLIENT_PID="$CLIENT_PID"

  # Run the real guard on the hub side. The temporary worker only satisfies
  # the lan_dev() USB-Ethernet liveness check for the eth0 test interface.
  printf "1\n" > /out/route-blocker
  printf "eth0\n" > /out/route-lan-dev
  printf "nameserver 192.168.77.1\n" > /out/route-resolv.conf
  mkdir -p /out/route-sys/class/net/eth0
  sleep 300 &
  echo $! > /out/route-guard-worker.pid
  env GUARD_PATH=/usr/sbin:/usr/bin:/sbin:/bin \
    GUARD_BLOCKER=/out/route-blocker \
    GUARD_GATEWAY_STATE=/out/route-gateway \
    GUARD_PID_FILE=/out/route-guard.pid \
    GUARD_CAPS_FILE=/out/route-guard.caps \
    GUARD_LAN_DEV_FILE=/out/route-lan-dev \
    GUARD_SYS=/out/route-sys \
    GUARD_USBETH_WIFI_OFF=/out/route-no-wifi-off \
    GUARD_USBETH_PID=/out/route-guard-worker.pid \
    GUARD_USBETH_SERVICE=/out/route-no-service \
    GUARD_RESOLV=/out/route-resolv.conf \
    GUARD_DNS_STATE=/out/route-dns-routes \
    GUARD_LOG=/out/guard.log \
    GUARD_LINK_STATE=/out/route-link-state \
    sh /src/offline_egress_guard.sh tick
  route -n > /out/route-table.txt 2>&1
fi
if [ "${FW203:-0}" = 1 ]; then
  # Fake hal (wifi.status/rf.info over the stock LTCP hal channel; Wi-Fi
  # "joins" 20 s in, so the boot check settles offline first) and a fake
  # software-update service on the gateway address. The seeded discovery
  # cache points every service identifier at the fake, as a hub that was
  # online while the Logitech cloud lived would have cached.
  ip addr add 192.168.77.1/24 dev eth0p
  echo "192.168.77.1 ping.myharmony.com svcs.myharmony.com sus.dhg.myharmony.com" >> "$HUB"/etc/hosts
  FAKE_WIFI_DELAY_S=20 python3 /src/fake_hal.py > /out/fake-hal.log 2>&1 &
  python3 /src/fake_sus.py empty > /out/fake-sus.log 2>&1 &
fi
if [ "${WEDGE:-0}" = 1 ]; then
  # Fake hal (Wi-Fi up after 6s so 8088 and discoveryTimer start cleanly first),
  # fake SUS returning empty responses (forcing status 5), and a silent
  # discovery server that wedges the engine once the short discovery cache
  # expires (~16s).
  ip addr add 192.168.77.1/24 dev eth0p
  echo "192.168.77.1 ping.myharmony.com svcs.myharmony.com sus.dhg.myharmony.com" >> "$HUB"/etc/hosts
  FAKE_WIFI_DELAY_S=6 python3 /src/fake_hal.py > /out/fake-hal.log 2>&1 &
  python3 /src/fake_sus.py empty > /out/fake-sus.log 2>&1 &
  python3 /src/fake_discovery_silent.py > /out/fake-discovery.log 2>&1 &
fi
if [ -n "${CLOUD:-}" ]; then
  # A dead Logitech cloud (run.sh --cloud hang|refuse). No cloud name is put
  # in /etc/hosts: with the blocker on the HTTP guard refuses a cloud URL
  # before any socket is opened, so no cloud name can reach TCP by name
  # anyway, and a hosts entry would let gethostbyname_r answer from the files
  # database (nsswitch.conf has "hosts: files dns") and hide the DNS lookup
  # this run exists to exercise. Every cloud name therefore has to go to the
  # fake resolver: hang never answers, refuse says NXDOMAIN at once. The
  # gateway still listens on the cloud ports for anything that connects by
  # address. Keep that gateway in a peer namespace so the engine has only one
  # non-loopback address and cannot start on the fake cloud by accident.
  mount -t proc proc /proc
  rm -f /out/cloud-peer.pid
  unshare --net --fork sh -c "echo \$\$ > /out/cloud-peer.pid; exec sleep 900" &
  _wait=0
  while [ ! -s /out/cloud-peer.pid ] && [ "$_wait" -lt 100 ]; do
    sleep 0.1
    _wait=$((_wait + 1))
  done
  [ -s /out/cloud-peer.pid ] || { echo "cannot start the cloud peer namespace" >&2; exit 96; }
  CLOUD_PEER_PID=$(cat /out/cloud-peer.pid)
  ip link set eth0p netns "$CLOUD_PEER_PID" || { echo "cannot move the cloud peer veth" >&2; exit 97; }
  nsenter -t "$CLOUD_PEER_PID" -n ip link set lo up
  nsenter -t "$CLOUD_PEER_PID" -n ip link set eth0p up
  nsenter -t "$CLOUD_PEER_PID" -n ip addr add 192.168.77.1/24 dev eth0p
  printf "nameserver 192.168.77.1\n" > "$HUB"/etc/resolv.conf
  nsenter -t "$CLOUD_PEER_PID" -n python3 /src/fake_cloud.py "$CLOUD" > /out/fake-cloud.log 2>&1 &
  # hal answers wifi.status straight away, so isInternetAvailable() gets past
  # its Wi-Fi checks and reaches the DNS lookup the run is about. It stays on
  # hub loopback, where the engine connects to it.
  FAKE_WIFI_DELAY_S=0 python3 /src/fake_hal.py > /out/fake-hal.log 2>&1 &
fi

mount -t proc proc "$HUB"/proc 2>/dev/null || mount --rbind /proc "$HUB"/proc
mount --rbind /dev "$HUB"/dev 2>/dev/null

: > /out/verdict
: > /out/hbus.log
HUB_ID=$(cat "$HUB"/data/codex/hub_id)

# The stock start line (etc/init.d/rcS), without --syslog so the log comes
# to us instead of syslogd.
chroot "$HUB" /bin/sh -c "cd /opt/luaworks && exec ./luaworks --datadir=/data" > /out/engine.log 2>&1 &
ENGINE=$!

ready=0
waited=0
while [ "$waited" -lt "$READY_TIMEOUT" ]; do
  if grep -q "hbushttpserverconnector.*server started .*8088" /out/engine.log; then
    ready=1
    break
  fi
  kill -0 "$ENGINE" 2>/dev/null || break
  # A dead task at startup is the answer already; do not wait out the clock.
  grep -q "TASK [0-9]* \[.*\] ERROR:" /out/engine.log && break
  sleep 1
  waited=$((waited + 1))
done
# Some stock builds buffer the startup marker until after the first request.
# Accept a real HBUS answer when the marker has not flushed; do not add a
# probe to runs whose marker is already present.
ready_note=""
if [ "$ready" -ne 1 ]; then
  timeout "$READY_TIMEOUT" chroot "$HUB" /data/codex/bin/codex_hbus "$HUB_ID" "harmony.engine?getCurrentActivity" "{}" > /out/readiness-probe.log 2>&1 || true
  if grep -q "\"code\":200" /out/readiness-probe.log 2>/dev/null; then
    ready=1
    ready_note=" (direct hbus probe)"
  fi
fi
echo "ready=$ready after ${waited}s${ready_note}" >> /out/verdict
if [ "$ready" -ne 1 ]; then
  if kill -0 "$ENGINE" 2>/dev/null; then
    fail "the engine did not open its local API port (8088); waited ${waited}s of ${READY_TIMEOUT}s"
  else
    fail "the engine process exited during startup"
  fi
fi

# What init.sh does about 70 s after boot, with the shipped codex_hbus, then
# the call the home screen makes to read what is on.
hbus() {
  echo "== $1 $2" >> /out/hbus.log
  reply=$(chroot "$HUB" /data/codex/bin/codex_hbus "$HUB_ID" "$1" "$2" 2>&1)
  echo "$reply" >> /out/hbus.log
  case $reply in
    *\"code\":200*) return 0 ;;
  esac
  fail "$1 $2 did not answer 200: $(echo "$reply" | tr -d "\r" | sed -n 1p | cut -c1-160)"
}
if [ "$ready" -eq 1 ] && [ "${FW203:-0}" = 1 ]; then
  # #402/#377 regression: with the Logitech update service answering a partial
  # 200 (empty "responses"), the stock check sets fwStatus.status to 5 and
  # then dies indexing the missing per-request data (softwareupdate.lua
  # checkForAllPackageUpdates), so the status stays 5 for the whole boot and
  # harmony.log?put answers 203. The root tool settles it with the check the
  # boot code itself uses — caller "packagemgr", one package, retryCount 0,
  # which makes no network request and ends in resetStatus() (5 -> 0).
  : > /out/fw.log
  fw() { echo "== $1 $2" >> /out/fw.log; r=$(chroot "$HUB" /data/codex/bin/codex_hbus "$HUB_ID" "$1" "$2" 2>&1); echo "$r" >> /out/fw.log; echo "$r"; }
  fwcode() { echo "$1" | grep -o "\"code\":[0-9]*" | head -1 | cut -d: -f2; }
  fwst() { fw "setup.firmware?status" "{}" | grep -o "\"status\":[0-9]*" | tail -1 | cut -d: -f2; }
  i=0
  while [ $i -lt 60 ]; do grep -q "resetTime value is changed" /out/engine.log && break; sleep 1; i=$((i + 1)); done
  sleep 16
  st0=$(fwst); echo "--- st0=$st0 (boot settled offline)" >> /out/fw.log
  [ "$st0" = 0 ] || fail "fw203: expected status 0 after the offline boot settle, got $st0"
  m=$(fw "harmony.log?put" "{\"resource\":[{\"fileName\":\"../etc/tdeenable\",\"data\":\"1\\n\"}]}")
  [ "$(fwcode "$m")" = 200 ] || fail "fw203: marker write before the wedge did not answer 200: $(echo "$m" | cut -c1-160)"
  echo "--- trigger check (caller=packagemgr retryCount=1): partial SUS answer wedges the status at 5" >> /out/fw.log
  fw "setup.firmware?check" "{\"caller\":\"packagemgr\",\"retryCount\":1,\"package\":[\"rootcertificates\"]}" > /dev/null
  st1=$(fwst); echo "--- st1=$st1 (wedged at 5)" >> /out/fw.log
  [ "$st1" = 5 ] || fail "fw203: expected the check to wedge at status 5, got $st1"
  m=$(fw "harmony.log?put" "{\"resource\":[{\"fileName\":\"../etc/tdeenable\",\"data\":\"1\\n\"}]}")
  [ "$(fwcode "$m")" = 203 ] || fail "fw203: marker write while wedged did not answer 203: $(echo "$m" | cut -c1-160)"
  echo "--- settle check (caller=packagemgr retryCount=0)" >> /out/fw.log
  fw "setup.firmware?check" "{\"caller\":\"packagemgr\",\"retryCount\":0,\"package\":[\"rootcertificates\"]}" > /dev/null
  st2=$(fwst); echo "--- st2=$st2 (settled)" >> /out/fw.log
  [ "$st2" = 0 ] || fail "fw203: settle check left status at $st2, expected 0"
  m=$(fw "harmony.log?put" "{\"resource\":[{\"fileName\":\"../etc/tdeenable\",\"data\":\"1\\n\"}]}")
  [ "$(fwcode "$m")" = 200 ] || fail "fw203: marker write after the settle did not answer 200: $(echo "$m" | cut -c1-160)"
  grep -q "resetStatus: to 0 from 5" /out/engine.log || fail "fw203: engine log does not show resetStatus settling 5 -> 0"
fi

if [ "$ready" -eq 1 ] && [ "${WEDGE:-0}" = 1 ]; then
  # #402/#377 discovery wedge: the Logitech discovery server accepts the TCP
  # connection and never answers, and fake_sus.py empty forces status 5.
  # Stage 1 measures the startup window; Stage 2 runs the real tool from a cold
  # wedged hub with no manual step.
  HUB="$HUB" HUB_ID="$HUB_ID" python3 -I /src/wedge_probe.py > /out/wedge-probe.log 2>&1 || fail "discovery-wedge: the settle/marker write was not processed inside the probe window (see wedge-summary.txt)"
  HUB="$HUB" HUB_ID="$HUB_ID" ENGINE_PID="$ENGINE" python3 -I /src/wedge_root_test.py > /out/wedge-root.log 2>&1 || fail "discovery-wedge: root tool failed from a cold wedged hub (see wedge-root.log)"
fi

if [ "$ready" -eq 1 ] && [ "${WEDGE:-0}" != 1 ]; then
  hbus "harmony.automation?discover" "{\"gatewayType\":\"codexactivity\"}"
  hbus "harmony.automation?discover" "{\"gatewayType\":\"codexmqtt\"}"
  hbus "harmony.engine?getCurrentActivity" "{}"
  # #377: the root tool writes /etc/tdeenable with harmony.log?put, which the
  # stock firmware answers 203 while the software-update status is 2, 4 or 5.
  # With the cloud blocker on we do not start the stock boot package check, so
  # the status has to be settled by our own offline settle, or the hub cannot
  # be rooted over LAN at all.
  hbus "harmony.log?put" "{\"resource\":[{\"fileName\":\"../etc/tdeenable\",\"data\":\"1\\n\"}]}"
  # Let the plugin worker loops and the delayed stock tasks run a few passes.
  sleep "$SETTLE_SECONDS"
  kill -0 "$ENGINE" 2>/dev/null || fail "the engine process exited after startup"
fi

# --webui: codex_webui against this same engine. Every codex_hbus the web UI
# starts (its fallback, and the engine-bound background calls) is counted by a
# wrapper around the shipped helper; the checks run in webui_checks.py, which
# stops the engine at the end.
if [ "$ready" -eq 1 ] && [ "${WEBUI:-0}" = 1 ]; then
  cat > "$HUB"/data/codex/bin/codex_hbus <<WRAP
#!/bin/sh
echo "\$\$ \$2" >> /data/codex/helper-execs.log
exec /data/codex/bin/codex_hbus.real "\$@"
WRAP
  chmod 755 "$HUB"/data/codex/bin/codex_hbus
  : > "$HUB"/data/codex/helper-execs.log
  ENGINE_PID=$ENGINE python3 -I /src/webui_checks.py || fail "codex_webui checks failed (see the report below)"
fi

# --remote-image: fetch a stored multi-chunk background through the stock
# engine LTCP server, the way a screen remote does. The response is raw JSON
# plus the picture binary tail, checked byte for byte. Probe counters in the
# response prove the handler tickles the watchdog and yields between read
# chunks. The old coroutine.running() access died in the task sandbox first.
if [ "$ready" -eq 1 ] && [ "${REMOTE_IMAGE:-0}" = 1 ]; then
  if REMOTE_IMAGE_FILE="$HUB/data/resources/bg_engineboot.png" \
      python3 -I /src/remote_image_probe.py > /out/remote-image.log 2>&1; then
    cat /out/remote-image.log >> /out/verdict
  else
    [ ! -f /out/remote-image.log ] || cat /out/remote-image.log >> /out/verdict
    fail "remote image was not served through the engine"
  fi
  echo "remote-image probe ran" >> /out/verdict
fi

# --cloud: ten minutes against a dead Logitech cloud, with Melodious installed
# and the blocker on. cloud_checks.py drives the engine through the shipped
# helper and fails on a missed or slow answer, or a stall in the engine log.
if [ "$ready" -eq 1 ] && [ -n "${CLOUD:-}" ]; then
  ENGINE_PID=$ENGINE CLOUD="$CLOUD" python3 -I /src/cloud_checks.py \
    || fail "the engine stalled against a '$CLOUD' cloud (see the report below)"
fi

# --mode2 (#278): a hub left in mode 2. The first boot must move it to mode 3
# with a copy kept, seed Context, Settings and CapabilityList and the setup
# flag, and ask for one restart; the second boot (the restart, played by
# stopping the engine and starting it again over the same /data) must find mode
# 3, change nothing, ask for nothing, and report mode 3 to a remote.
if [ "$ready" -eq 1 ] && [ "${MODE2:-0}" = 1 ]; then
  PROV="$HUB"/data/luaworks/provision
  : > /out/mode2-report.txt
  m2() { echo "$*" >> /out/mode2-report.txt; }
  grep -q -F "codex hub setup: mode 2 changed to 3" /out/engine.log || fail "mode2: the engine log does not say the mode was changed"
  grep -q "\"mode\":3" "$PROV"/preferences && ! grep -q "\"mode\":2" "$PROV"/preferences || fail "mode2: the preferences file does not hold mode 3"
  m2 "first boot: preferences now hold $(grep -o "\"mode\":[0-9]*" "$PROV"/preferences)"
  cmp -s "$PROV"/preferences.mode2.bak /seed/codex/mode2-original.txt || fail "mode2: preferences.mode2.bak is not the original file, byte for byte"
  m2 "first boot: preferences.mode2.bak is the original, byte for byte"
  for name in Context Settings CapabilityList; do
    [ -s "$HUB"/data/resources/$name.json ] || fail "mode2: $name was not seeded"
    grep -q -F "codex blank hub; seeded minimal $name" /out/engine.log || fail "mode2: the engine log does not say $name was seeded"
  done
  grep -q "\"isSetupComplete\":true" "$HUB"/data/luaworks/tasks/harmonywebservices/core/statedigest || fail "mode2: statedigest isSetupComplete is not true"
  m2 "first boot: Context, Settings and CapabilityList seeded; statedigest isSetupComplete true"
  # The restart waits 15 s after the change.
  i=0
  while [ $i -lt 45 ] && [ ! -f "$HUB"/data/codex/reboot-called ]; do sleep 1; i=$((i + 1)); done
  [ -f "$HUB"/data/codex/reboot-called ] || fail "mode2: no restart was asked for within 45 s"
  [ "$(grep -c restart "$HUB"/data/codex/reboot-called 2>/dev/null)" = 1 ] || fail "mode2: the restart was not asked for exactly once"
  m2 "first boot: the restart was asked for once (/sbin/reboot, played by a stand-in script)"
  cp /out/engine.log /out/engine-boot1.log

  # The restart: stop the engine, start it again over the same /data.
  kill -9 "$ENGINE" 2>/dev/null
  for pid in $(pidof luaworks 2>/dev/null); do kill -9 "$pid" 2>/dev/null; done
  sleep 2
  chroot "$HUB" /bin/sh -c "cd /opt/luaworks && exec ./luaworks --datadir=/data" > /out/engine2.log 2>&1 &
  ENGINE=$!
  ready2=0
  i=0
  while [ $i -lt "$READY_TIMEOUT" ]; do
    grep -q "hbushttpserverconnector.*server started .*8088" /out/engine2.log && { ready2=1; break; }
    kill -0 "$ENGINE" 2>/dev/null || break
    sleep 1
    i=$((i + 1))
  done
  [ "$ready2" = 1 ] || fail "mode2: the engine did not come up the second time"
  if [ "$ready2" = 1 ]; then
    grep -q -F "codex hub setup: mode 2 changed to 3" /out/engine2.log && fail "mode2: the second boot changed the mode again"
    grep -q -F "codex hub setup" /out/engine2.log && m2 "second boot: $(grep -F "codex hub setup" /out/engine2.log | head -1 | cut -c1-160)"
    cmp -s "$PROV"/preferences.mode2.bak /seed/codex/mode2-original.txt || fail "mode2: the second boot touched preferences.mode2.bak"
    [ ! -f "$PROV"/preferences.mode2.bak.1 ] || fail "mode2: the second boot rotated the copy"
    reply=$(chroot "$HUB" /data/codex/bin/codex_hbus "$HUB_ID" "setup.account?getProvisionInfo" "{}" 2>&1)
    echo "== getProvisionInfo (second boot)" >> /out/hbus.log
    echo "$reply" >> /out/hbus.log
    case $reply in
      *\"mode\":3*) m2 "second boot: getProvisionInfo answers mode 3 (what a remote compares)" ;;
      *) fail "mode2: getProvisionInfo on the second boot does not answer mode 3: $(echo "$reply" | tr -d "\r" | cut -c1-200)" ;;
    esac
    sleep 20
    [ "$(grep -c restart "$HUB"/data/codex/reboot-called 2>/dev/null)" = 1 ] || fail "mode2: the second boot asked for a restart"
    grep -q -F "codex blank hub; seeded minimal" /out/engine2.log && fail "mode2: the second boot seeded again"
    m2 "second boot: nothing changed, no second restart, nothing seeded again"
    cp /out/engine2.log /out/engine.log.second
    if grep -q -E "^[A-Z][a-z]{2} [0-9]{2} [0-9:]{8}[[:space:]]+ERROR[[:space:]]|stack traceback:|attempt to |^/usr/bin/lua: " /out/engine2.log; then
      fail "mode2: the engine log of the second boot has Lua errors"
    fi
  fi
  # The shipped codex_webui, against the same hub put back in mode 2.
  if [ "$ready2" = 1 ] && [ "${WEBUI:-0}" = 1 ]; then
    HUB="$HUB" python3 -I /src/mode2_route_check.py >> /out/mode2-report.txt 2>&1 || fail "mode2: the repair route on the shipped codex_webui failed (see mode2-report.txt)"
  fi
  # The hooks below are checked on the log of the first boot.
  cp /out/engine-boot1.log /out/engine.log
fi

# Any Lua error at load or in a task. The engine logs a dead task as
# "ERROR ... TASK n [ file ] ERROR:file:line: message" plus a traceback.
ENGINE_LOG_FOR_ERRORS=/out/engine.log
if [ "${FW203:-0}" = 1 ] || [ "${WEDGE:-0}" = 1 ]; then
  ENGINE_LOG_FOR_ERRORS=/out/engine-filtered.log
  grep -v -E "invalid_backup_status_5|backupStatus is 5|system_safecall_failed|softwareupdate.lua:[0-9]+: attempt to index field|stack traceback:" /out/engine.log > "$ENGINE_LOG_FOR_ERRORS" || true
fi
if grep -q -E "^[A-Z][a-z]{2} [0-9]{2} [0-9:]{8}[[:space:]]+ERROR[[:space:]]|stack traceback:|attempt to |^/usr/bin/lua: " "$ENGINE_LOG_FOR_ERRORS"; then
  fail "the engine log has Lua errors:"
  grep -E -A4 "^[A-Z][a-z]{2} [0-9]{2} [0-9:]{8}[[:space:]]+ERROR[[:space:]]|^/usr/bin/lua: " "$ENGINE_LOG_FOR_ERRORS" | cut -c1-300 | sed -n 1,40p >> /out/verdict
fi

# Our own startup hooks have to be in, not just absent without an error.
for marker in \
    "codex fire-and-forget broadcastEvent installed" \
    "codex cloud HTTP guard installed" \
    "codex cloud DNS guard installed" \
    "codex cloud async HTTP guard installed" \
    "codex offline internet check installed" \
    "codex offline discovery guard installed" \
    "codex offline HBus guards registered" \
    "codex activity restrictions installed"; do
  grep -q -F "$marker" /out/engine.log || fail "missing from the engine log: $marker"
done
if [ "${FW203:-0}" != 1 ] && [ "${WEDGE:-0}" != 1 ]; then
  grep -q -F "codex software-update status settled for the offline boot" /out/engine.log || fail "missing from the engine log: codex software-update status settled for the offline boot"
fi

kill -9 -1 2>/dev/null
grep -q "^FAIL" /out/verdict && exit 1
exit 0
'
