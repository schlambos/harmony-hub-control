#!/bin/sh
# engine-boot: does the hub's real Lua engine start with our Lua in it?
#
# Every other Lua suite loads our files into LuaJIT on the test machine with
# stubs for the engine. This one starts the engine itself: the stock MIPS
# /usr/bin/lua, luaworks.so and /opt/luaworks from the 4.15.600 firmware, under
# qemu-mips in a chroot, with payload/scripts/netservicestarter.lua,
# payload/activity/codexactivity.lua and payload/mqtt/codexmqtt.lua installed
# where the installer puts them. It fails when
#   - the engine logs any Lua error (a task that dies at load, a traceback),
#   - the engine never opens its local API port (8088), or exits,
#   - the shipped codex_hbus cannot load both plugins the way init.sh does, or
#     read the current activity the way the home screen does,
#   - one of our startup hooks is missing from the log.
# That is issue #362: a call the engine's task sandbox does not have killed
# netservicestarter at startup, so the hub stayed on a red light.
#
#   sh tools/engine-boot-test/run.sh
#   sh tools/engine-boot-test/run.sh --netservicestarter FILE   # boot another copy
#   sh tools/engine-boot-test/run.sh --keep DIR                 # keep the logs
#   sh tools/engine-boot-test/run.sh --mode2                    # a hub left in mode 2 (#278): repaired at boot, seeded at mode 3, restarted once, quiet after
#   sh tools/engine-boot-test/run.sh --fw203                    # stock-boot 203 wedge + settle (#402/#377)
#   sh tools/engine-boot-test/run.sh --discovery-wedge          # silent discovery server + settle (#402/#377)
#   sh tools/engine-boot-test/run.sh --webui-baseline DIR       # measure another build
#
# --routes starts the shipped web UI and the real egress guard, then makes
# source-bound HTTP requests from a separate client network namespace. It runs
# only those route checks, not the timing-sensitive web UI suite below.
# --webui starts the shipped MIPS codex_webui in the same sandbox, pointed at
# the real engine's 8088, and drives it over HTTP (webui_checks.py): activity
# state and start, a tap, a hold and release, the state-digest poll (20 times),
# and an engine Bluetooth pairing call. For each call the engine log has to
# show the request arriving and the matching answer, and codex_webui has to
# return that answer, with no helper exec. Then the engine is stopped: a call
# in flight when it dies has to report "outcome unknown" and nothing is
# re-sent, and calls made with the engine down have to fall back to the helper
# exec, once each. --webui-baseline DIR does the same measurements with the
# codex_webui and codex_hbus found in DIR (for example the build from main),
# counting only: it makes no claim about in-process calls. Its results are
# the "before" for the engine-connection count.
#
# The firmware is Logitech's, so it is never in the repository or in CI. The
# suite looks for its root filesystem in $STOCK_ROOTFS_DIR, re/rootfs-pristine
# and ../re/rootfs-pristine, and reports SKIP when there is none. With the
# firmware present it needs a running Docker (Linux 6.7+ for private
# binfmt_misc, or a host qemu-mips F-flag registration on older kernels):
# no Docker is then a failure, not a skip, so the check can't go quiet on the
# machines that have the firmware. ENGINE_BOOT_ALLOW_NO_DOCKER=1 turns that
# into a skip.
#
# What it can't show: hal is not running (no IR, RF, Bluetooth or LED), the
# kernel is the host's, and timing is not a hub's. So the LTCP path (codex_webui
# talking to hal) is not covered here, with or without --webui; the fake-server
# tests cover it.
set -eu

HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
REPO_ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)
IMAGE=melodious-engine-boot:3

NETSERVICESTARTER="$REPO_ROOT/payload/scripts/netservicestarter.lua"
GUARD="$REPO_ROOT/payload/scripts/offline_egress_guard.sh"
KEEP=""
WEBUI=0
ROUTE_CHECKS=0
FW203=0
WEDGE=0
REMOTE_IMAGE=0
MODE2=0
CLOUD=""
BASELINE=0
WEBUI_BIN="$REPO_ROOT/payload/bin/codex_webui"
HBUS_BIN="$REPO_ROOT/payload/bin/codex_hbus"
while [ "$#" -gt 0 ]; do
  case $1 in
    --netservicestarter) NETSERVICESTARTER=$2; shift 2 ;;
    --guard) GUARD=$2; shift 2 ;;
    --keep) KEEP=$2; shift 2 ;;
    --webui) WEBUI=1; shift ;;
    --routes) ROUTE_CHECKS=1; WEBUI=1; shift ;;
    --remote-image) REMOTE_IMAGE=1; shift ;;
    --mode2) MODE2=1; shift ;;
    --fw203) FW203=1; shift ;;
    --discovery-wedge) WEDGE=1; shift ;;
    --cloud) CLOUD=$2; shift 2 ;;
    --webui-baseline)
      WEBUI=1; BASELINE=1
      WEBUI_BIN="$2/codex_webui"; HBUS_BIN="$2/codex_hbus"; shift 2 ;;
    *) echo "usage: $0 [--netservicestarter FILE] [--guard FILE] [--keep DIR] [--mode2] [--routes] [--webui | --webui-baseline DIR | --fw203 | --discovery-wedge | --cloud hang|refuse]" >&2; exit 2 ;;
  esac
done
if [ "$ROUTE_CHECKS" -eq 1 ] && [ -n "$CLOUD" ]; then
  echo "--routes and --cloud are separate harness modes" >&2
  exit 2
fi

ROOTFS=""
for candidate in "${STOCK_ROOTFS_DIR:-}" "$REPO_ROOT/re/rootfs-pristine" "$REPO_ROOT/../re/rootfs-pristine"; do
  [ -n "$candidate" ] || continue
  if [ -f "$candidate/usr/bin/lua" ] && [ -f "$candidate/opt/luaworks/main.lua" ] && [ -f "$candidate/opt/lib/luaworks.so" ]; then
    ROOTFS=$(CDPATH= cd -- "$candidate" && pwd)
    break
  fi
done
if [ -z "$ROOTFS" ]; then
  echo "SKIP: the stock firmware root filesystem is not present (re/rootfs-pristine or \$STOCK_ROOTFS_DIR); the engine was not booted"
  exit 0
fi

if ! docker info > /dev/null 2>&1; then
  if [ "${ENGINE_BOOT_ALLOW_NO_DOCKER:-}" = 1 ]; then
    echo "SKIP: Docker is not running; the engine was not booted"
    exit 0
  fi
  echo "FAIL: the firmware is present but Docker is not running, so the engine was not booted" >&2
  echo "      start Docker, or set ENGINE_BOOT_ALLOW_NO_DOCKER=1 to skip" >&2
  exit 1
fi
if ! docker image inspect "$IMAGE" > /dev/null 2>&1; then
  echo "building $IMAGE (once)"
  docker build -q -t "$IMAGE" "$HERE/docker" > /dev/null
fi

WORK=$(mktemp -d "${TMPDIR:-/tmp}/melodious-engine-boot.XXXXXX")
trap 'rm -rf "$WORK"' EXIT HUP INT TERM
mkdir -p "$WORK/src" "$WORK/seed" "$WORK/out"
# /out must be writable from the engine's user namespace. On native Linux
# with rootful Docker the bind-mounted directory belongs to the host user,
# who is unmapped inside that namespace, so namespace-root gets "cannot
# create /out/verdict: Permission denied" before the engine starts (#475).
# 1777 covers that; the enclosing mktemp directory stays private (0700).
# The sticky bit does not strand cleanup: files in a sticky directory may
# be deleted by the directory's owner, which is the user running this
# script, and --keep only reads the flat, world-readable files boot.sh
# writes there.
chmod 1777 "$WORK/out"

cp "$NETSERVICESTARTER" "$WORK/src/netservicestarter.lua"
if [ "$ROUTE_CHECKS" -eq 1 ]; then
  cp "$GUARD" "$WORK/src/offline_egress_guard.sh"
  cp "$HERE/route_checks.py" "$WORK/src/route_checks.py"
fi
if [ "$REMOTE_IMAGE" -eq 1 ]; then
  # Probe-only instrumentation, never shipped: count entries into the
  # keep-alive (which the buggy `coroutine` guard also reaches) and actual
  # yields, and return both in the response. That makes the check independent
  # of the engine's buffered log.
  python3 - "$WORK/src/netservicestarter.lua" <<'PY'
import sys
path = sys.argv[1]
with open(path) as f:
    text = f.read()
old = "local function remoteImageKeepAlive()\n  if type(system) == \"table\" then"
new = ("local function remoteImageKeepAlive()\n"
       "  REMOTE_IMAGE_TICKS = (REMOTE_IMAGE_TICKS or 0) + 1\n"
       "  if type(system) == \"table\" then")
assert text.count(old) == 1, "keep-alive entry not found"
text = text.replace(old, new)
old = "      pcall(system.yield)\n    end"
new = ("      pcall(system.yield)\n"
       "      REMOTE_IMAGE_YIELDS = (REMOTE_IMAGE_YIELDS or 0) + 1\n"
       "    end")
assert text.count(old) == 1, "yield site not found"
text = text.replace(old, new)
old = "    maxAge = 86400\n  }, nil, bytes)"
new = ("    maxAge = 86400,\n"
       "    probeTicks = REMOTE_IMAGE_TICKS or 0,\n"
       "    probeYields = REMOTE_IMAGE_YIELDS or 0\n"
       "  }, nil, bytes)")
assert text.count(old) == 1, "response body not found"
text = text.replace(old, new)
with open(path, "w") as f:
    f.write(text)
PY
fi
cp "$REPO_ROOT/payload/activity/codexactivity.lua" "$WORK/src/codexactivity.lua"
cp "$REPO_ROOT/payload/mqtt/codexmqtt.lua" "$WORK/src/codexmqtt.lua"
cp "$REPO_ROOT/payload/haautomation/haautomation.lua" "$WORK/src/haautomation.lua"
cp "$HBUS_BIN" "$WORK/src/codex_hbus"
if [ "$FW203" -eq 1 ] || [ "$WEDGE" -eq 1 ]; then
  cp "$HERE/fw203/fake_hal.py" "$WORK/src/fake_hal.py"
  cp "$HERE/fw203/fake_sus.py" "$WORK/src/fake_sus.py"
fi
if [ "$WEDGE" -eq 1 ]; then
  cp "$HERE/fw203/fake_discovery_silent.py" "$WORK/src/fake_discovery_silent.py"
  cp "$HERE/fw203/wedge_probe.py" "$WORK/src/wedge_probe.py"
  cp "$HERE/fw203/wedge_root_test.py" "$WORK/src/wedge_root_test.py"
  cp "$REPO_ROOT/tools/hub-root/harmony_xmpp_root_shell.py" "$WORK/src/harmony_xmpp_root_shell.py"
  cp "$REPO_ROOT/tools/hub-root/harmony_usb_bridge.py" "$WORK/src/harmony_usb_bridge.py"
  cp "$REPO_ROOT/tools/hub-root/dropbearmulti" "$WORK/src/dropbearmulti"
fi
if [ -n "$CLOUD" ]; then
  cp "$HERE/fake_cloud.py" "$WORK/src/fake_cloud.py"
  cp "$HERE/cloud_checks.py" "$WORK/src/cloud_checks.py"
  # hal is not in the firmware image the harness can run, so without this the
  # engine's wifi.status hbus call never answers and
  # common.isInternetAvailable() returns 500 before it reaches the DNS lookup
  # this run exists to exercise. The fake answers wifi.status with an ssid,
  # a gateway and an address, which is what that function checks before it
  # asks socket.dns.toip(prefMgr.environment or "ping.myharmony.com").
  cp "$HERE/fw203/fake_hal.py" "$WORK/src/fake_hal.py"
fi
if [ "$REMOTE_IMAGE" -eq 1 ]; then
  cp "$HERE/remote_image_probe.py" "$WORK/src/remote_image_probe.py"
  # A real 240x320 8-bit palette PNG (what remote-background-model.js
  # writes for a picture an Elite shows), made to compress into several
  # 8 KiB read chunks but stay under the 64 KiB serving cap.
  python3 - "$WORK/seed/bg_engineboot.png" <<'PY'
import random
import struct
import sys
import zlib

width, height = 240, 320
palette = []
for i in range(64):
    palette.append(bytes((i * 37 % 256, i * 73 % 256, i * 109 % 256)))
rows = []
rng = random.Random(12345)
for y in range(height):
    row = bytearray([0])
    row += bytes(rng.randrange(64) for _ in range(width))
    rows.append(bytes(row))

def chunk(kind, data):
    return struct.pack(">I", len(data)) + kind + data + struct.pack(
        ">I", zlib.crc32(kind + data) & 0xFFFFFFFF)

png = (b"\x89PNG\r\n\x1a\n" +
       chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 3, 0, 0, 0)) +
       chunk(b"PLTE", b"".join(palette)) +
       chunk(b"IDAT", zlib.compress(b"".join(rows), 9)) +
       chunk(b"IEND", b""))
with open(sys.argv[1], "wb") as f:
    f.write(png)
PY
fi

if [ "$WEBUI" -eq 1 ]; then
  [ -f "$WEBUI_BIN" ] && [ -f "$HBUS_BIN" ] || { echo "FAIL: $WEBUI_BIN or $HBUS_BIN is missing" >&2; exit 1; }
  cp "$WEBUI_BIN" "$WORK/src/codex_webui"
  cp "$HERE/webui_checks.py" "$WORK/src/webui_checks.py"
  if [ "$MODE2" -eq 1 ]; then cp "$HERE/mode2_route_check.py" "$WORK/src/mode2_route_check.py"; fi
fi

# A configured hub's /data, from fixtures only: the hub-emu resources, the
# index the engine keeps beside them, and the provisioning record a hub has
# after setup (a made-up hub id; codex_hbus must present the same one).
HUB_ID=12345678
mkdir -p "$WORK/seed/resources" "$WORK/seed/codex" "$WORK/seed/luaworks/provision"
cp "$REPO_ROOT"/tools/hub-emu/seed/resources/*.json "$WORK/seed/resources/"
if [ "$MODE2" -eq 1 ]; then
  # A hub Logitech's cloud activated as an Extender and that was rooted after:
  # nothing of the offline setup (Context, Settings, CapabilityList) was ever
  # seeded. The emulator's Settings.json is taken out so all three are absent.
  rm -f "$WORK/seed/resources/Settings.json" "$WORK/seed/resources/Context.json" "$WORK/seed/resources/CapabilityList.json"
fi
if [ "$WEDGE" -eq 1 ]; then
  printf '{"enableXMPP":1}\n' > "$WORK/seed/resources/AutomationConfig.json"
fi
{
  printf '{'
  sep=""
  for file in "$WORK"/seed/resources/*.json; do
    name=$(basename "$file" .json)
    printf '%s"%s":"{\\"hetag\\":\\"1\\",\\"etag\\":\\"\\\\\\"engine-boot-%s\\\\\\"\\",\\"type\\":\\"application\\\\/json\\"}"' "$sep" "$name" "$name"
    sep=","
  done
  if [ "$REMOTE_IMAGE" -eq 1 ]; then
    printf '%s"bg_engineboot":"{\\"hetag\\":\\"1\\",\\"etag\\":\\"engine-boot-bg\\",\\"type\\":\\"image/png\\"}"' "$sep"
  fi
  printf '}\n'
} > "$WORK/seed/resources/index.json"
echo "$HUB_ID" > "$WORK/seed/codex/hub_id"
if [ "$FW203" -eq 1 ]; then
  # Stock-like boot for the 203 wedge: no cloud blocker, so packagemgr runs,
  # plus the discovery cache a hub that was online while Logitech's cloud
  # lived still carries (every identifier pointing at the fake SUS).
  echo 0 > "$WORK/seed/codex/cloud_blocker.conf"
  mkdir -p "$WORK/seed/discovery"
  cp "$HERE/fw203/RuntimeConfig.json" "$WORK/seed/discovery/RuntimeConfig.json"
elif [ "$WEDGE" -eq 1 ]; then
  # Stock-like boot with fake SUS forcing status 5 and a short-lived
  # discovery cache (maxAge=11s, loaded at t=5s -> expires at t=16s) so the
  # engine answers on 8088 for ~10s after status 5 is forced and then wedges
  # against fake_discovery_silent.py.
  echo 0 > "$WORK/seed/codex/cloud_blocker.conf"
  mkdir -p "$WORK/seed/discovery"
  sed 's/"maxAge":86400/"maxAge":11/' "$HERE/fw203/RuntimeConfig.json" > "$WORK/seed/discovery/RuntimeConfig.json"
else
  echo 1 > "$WORK/seed/codex/cloud_blocker.conf"
fi
if [ "$MODE2" -eq 1 ]; then
  printf '{"accountId":"1","authToken":"engine-boot-token","configStale":false,"discoveryServerUri":"https://svcs.myharmony.com/Discovery/Discovery.svc","language":"en-US","mode":2,"name":"Engine Boot Test","remoteId":%s,"subscriptions":{}}\n' \
    "$HUB_ID" > "$WORK/seed/luaworks/provision/preferences"
  cp "$WORK/seed/luaworks/provision/preferences" "$WORK/seed/codex/mode2-original.txt"
else
printf '{"remoteId":%s,"mode":3,"name":"Engine Boot Test","accountId":"1","configStale":false,"language":"en-US","discoveryServerUri":"https://svcs.myharmony.com/Discovery/Discovery.svc"}\n' \
  "$HUB_ID" > "$WORK/seed/luaworks/provision/preferences"
fi

# CAP_SYS_ADMIN is for unshare and the mounts inside the container's own
# namespaces; the engine itself runs in a user namespace with no capability
# over the host. No network: the engine gets a private one inside.
rc=0
docker run --rm --network none \
  --cap-add SYS_ADMIN --security-opt apparmor=unconfined --security-opt seccomp=unconfined \
  --security-opt systempaths=unconfined \
  -e READY_TIMEOUT="${READY_TIMEOUT:-90}" -e SETTLE_SECONDS="${SETTLE_SECONDS:-6}" \
  -e WEBUI="$WEBUI" -e BASELINE="$BASELINE" -e FW203="$FW203" -e WEDGE="$WEDGE" \
  -e ROUTE_CHECKS="$ROUTE_CHECKS" \
  -e WEDGE_PROBE_SECONDS="${WEDGE_PROBE_SECONDS:-480}" -e CLOUD="$CLOUD" \
  -e REMOTE_IMAGE="$REMOTE_IMAGE" -e MODE2="$MODE2" \
  -e CLOUD_SECONDS="${CLOUD_SECONDS:-600}" -e CLOUD_TICK="${CLOUD_TICK:-20}" \
  -v "$ROOTFS:/rootfs:ro" -v "$WORK/src:/src:ro" -v "$WORK/seed:/seed:ro" -v "$WORK/out:/out" \
  -v "$HERE/boot.sh:/boot.sh:ro" \
  "$IMAGE" sh /boot.sh || rc=$?

if [ -n "$KEEP" ]; then
  mkdir -p "$KEEP"
  cp "$WORK"/out/* "$KEEP"/ 2>/dev/null || true
fi

if [ "$rc" -eq 0 ]; then
  sed -n 1p "$WORK/out/verdict"
  if [ "$FW203" -eq 1 ]; then
    echo "ok: fw203: the stock check wedged at status 5 offline (203), and the local settle check returned it to 0 (marker write 200)"
    cat "$WORK/out/fw.log" 2>/dev/null | grep "^---" || true
  fi
  if [ "$WEDGE" -eq 1 ]; then
    echo "ok: discovery-wedge: with the discovery server accepting TCP and never answering, the settle was processed and the marker write landed (200)"
    cat "$WORK/out/wedge-summary.txt" 2>/dev/null || true
  fi
  echo "ok: the stock engine booted with our Lua, loaded codexactivity and codexmqtt, and answered"
  if [ "$MODE2" -eq 1 ]; then
    cat "$WORK/out/mode2-report.txt"
    echo "ok: mode2: the mode 2 hub was moved to mode 3 with a copy kept, seeded, restarted once, and the next boot left it alone"
  fi
  if [ "$WEBUI" -eq 1 ]; then
    cat "$WORK/out/webui-report.txt"
    if [ "$ROUTE_CHECKS" -eq 1 ]; then
      cat "$WORK/out/route-report.txt"
      echo "ok: the web UI answered the source-bound route checks"
    elif [ "$BASELINE" -eq 1 ]; then
      echo "ok: measured the baseline build; counts only, no in-process claim"
    else
      echo "ok: codex_webui's in-process engine calls were answered by the real engine, and the fallbacks held"
    fi
  fi
  if [ -n "$CLOUD" ]; then
    cat "$WORK/out/cloud-report.txt"
    echo "ok: the engine stayed responsive for the whole window with the cloud in '$CLOUD' mode"
  fi
  exit 0
fi
echo "engine-boot failed (exit $rc)"
[ -f "$WORK/out/verdict" ] && cat "$WORK/out/verdict"
if [ -f "$WORK/out/webui-report.txt" ]; then
  echo "--- codex_webui checks"
  cut -c1-400 "$WORK/out/webui-report.txt"
fi
if [ -f "$WORK/out/route-report.txt" ]; then
  echo "--- inbound route checks"
  cat "$WORK/out/route-report.txt"
fi
if [ -f "$WORK/out/mode2-report.txt" ]; then
  echo "--- mode 2 checks"
  cut -c1-400 "$WORK/out/mode2-report.txt"
fi
if [ -f "$WORK/out/cloud-report.txt" ]; then
  echo "--- cloud blocker checks"
  cut -c1-400 "$WORK/out/cloud-report.txt"
fi
if [ -f "$WORK/out/fw.log" ]; then
  echo "--- fw203 probe"
  cut -c1-300 "$WORK/out/fw.log"
fi
if [ -f "$WORK/out/wedge-summary.txt" ]; then
  echo "--- discovery-wedge probe"
  cat "$WORK/out/wedge-summary.txt"
  [ -f "$WORK/out/wedge-timeline.jsonl" ] && cut -c1-300 "$WORK/out/wedge-timeline.jsonl" | tail -n 30
  [ -f "$WORK/out/fake-discovery.log" ] && cut -c1-300 "$WORK/out/fake-discovery.log"
  [ -f "$WORK/out/wedge-root.log" ] && tail -n 40 "$WORK/out/wedge-root.log" | cut -c1-300
fi
if [ -f "$WORK/out/hbus.log" ]; then
  echo "--- codex_hbus"
  cut -c1-300 "$WORK/out/hbus.log"
fi
if [ -f "$WORK/out/engine.log" ]; then
  echo "--- engine log (last 40 lines)"
  tail -n 40 "$WORK/out/engine.log" | cut -c1-300
fi
exit 1
