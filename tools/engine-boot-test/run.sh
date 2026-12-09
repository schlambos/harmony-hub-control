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
#
# The firmware is Logitech's, so it is never in the repository or in CI. The
# suite looks for its root filesystem in $STOCK_ROOTFS_DIR, re/rootfs-pristine
# and ../re/rootfs-pristine, and reports SKIP when there is none. With the
# firmware present it needs a running Docker (Linux 6.7 or newer inside it):
# no Docker is then a failure, not a skip, so the check can't go quiet on the
# machines that have the firmware. ENGINE_BOOT_ALLOW_NO_DOCKER=1 turns that
# into a skip.
#
# What it can't show: hal is not running (no IR, RF, Bluetooth or LED), the
# kernel is the host's, and timing is not a hub's.
set -eu

HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
REPO_ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)
IMAGE=melodious-engine-boot:1

NETSERVICESTARTER="$REPO_ROOT/payload/scripts/netservicestarter.lua"
KEEP=""
while [ "$#" -gt 0 ]; do
  case $1 in
    --netservicestarter) NETSERVICESTARTER=$2; shift 2 ;;
    --keep) KEEP=$2; shift 2 ;;
    *) echo "usage: $0 [--netservicestarter FILE] [--keep DIR]" >&2; exit 2 ;;
  esac
done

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

cp "$NETSERVICESTARTER" "$WORK/src/netservicestarter.lua"
cp "$REPO_ROOT/payload/activity/codexactivity.lua" "$WORK/src/codexactivity.lua"
cp "$REPO_ROOT/payload/mqtt/codexmqtt.lua" "$WORK/src/codexmqtt.lua"
cp "$REPO_ROOT/payload/bin/codex_hbus" "$WORK/src/codex_hbus"

# A configured hub's /data, from fixtures only: the hub-emu resources, the
# index the engine keeps beside them, and the provisioning record a hub has
# after setup (a made-up hub id; codex_hbus must present the same one).
HUB_ID=12345678
mkdir -p "$WORK/seed/resources" "$WORK/seed/codex" "$WORK/seed/luaworks/provision"
cp "$REPO_ROOT"/tools/hub-emu/seed/resources/*.json "$WORK/seed/resources/"
{
  printf '{'
  sep=""
  for file in "$WORK"/seed/resources/*.json; do
    name=$(basename "$file" .json)
    printf '%s"%s":"{\\"hetag\\":\\"1\\",\\"etag\\":\\"\\\\\\"engine-boot-%s\\\\\\"\\",\\"type\\":\\"application\\\\/json\\"}"' "$sep" "$name" "$name"
    sep=","
  done
  printf '}\n'
} > "$WORK/seed/resources/index.json"
echo "$HUB_ID" > "$WORK/seed/codex/hub_id"
echo 1 > "$WORK/seed/codex/cloud_blocker.conf"
printf '{"remoteId":%s,"mode":3,"name":"Engine Boot Test","accountId":"1","configStale":false,"language":"en-US","discoveryServerUri":"https://svcs.myharmony.com/Discovery/Discovery.svc"}\n' \
  "$HUB_ID" > "$WORK/seed/luaworks/provision/preferences"

# CAP_SYS_ADMIN is for unshare and the mounts inside the container's own
# namespaces; the engine itself runs in a user namespace with no capability
# over the host. No network: the engine gets a private one inside.
rc=0
docker run --rm --network none \
  --cap-add SYS_ADMIN --security-opt apparmor=unconfined --security-opt seccomp=unconfined \
  --security-opt systempaths=unconfined \
  -e READY_TIMEOUT="${READY_TIMEOUT:-90}" -e SETTLE_SECONDS="${SETTLE_SECONDS:-6}" \
  -v "$ROOTFS:/rootfs:ro" -v "$WORK/src:/src:ro" -v "$WORK/seed:/seed:ro" -v "$WORK/out:/out" \
  -v "$HERE/boot.sh:/boot.sh:ro" \
  "$IMAGE" sh /boot.sh || rc=$?

if [ -n "$KEEP" ]; then
  mkdir -p "$KEEP"
  cp "$WORK"/out/* "$KEEP"/ 2>/dev/null || true
fi

if [ "$rc" -eq 0 ]; then
  sed -n 1p "$WORK/out/verdict"
  echo "ok: the stock engine booted with our Lua, loaded codexactivity and codexmqtt, and answered"
  exit 0
fi
echo "engine-boot failed (exit $rc)"
[ -f "$WORK/out/verdict" ] && cat "$WORK/out/verdict"
if [ -f "$WORK/out/hbus.log" ]; then
  echo "--- codex_hbus"
  cut -c1-300 "$WORK/out/hbus.log"
fi
if [ -f "$WORK/out/engine.log" ]; then
  echo "--- engine log (last 40 lines)"
  tail -n 40 "$WORK/out/engine.log" | cut -c1-300
fi
exit 1
