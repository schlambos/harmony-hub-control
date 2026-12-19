#!/bin/sh
# Disposable Docker proof for the Wii worker and generic radio capability.
# Builds the real MIPS plugin-service with the pinned Zig, then runs the
# production jail, existing compat/fault harnesses and native fake workers as
# root under qemu-user. Only this container, its loopback and its own /data and
# /var/run/sdp are touched. The container is removed; no image is pruned.
set -eu
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)
TMP=$(mktemp -d "$ROOT/build/wii-jail-test.XXXXXX")
trap 'rm -rf "$TMP"' EXIT HUP INT TERM
ZIG=${OFFICIAL_ZIG:-$HOME/Repos/harmony/toolchains/zig-aarch64-macos-0.16.0/zig}
[ -x "$ZIG" ] || ZIG=$(command -v zig)
: "${ZIG:?set OFFICIAL_ZIG to the pinned Zig}"
cd "$ROOT"
"$ZIG" cc -target mips-linux-musleabi -Os -static -s \
  -Wl,-T,"$ROOT/build/discard-mips-pdr.ld" \
  -ffunction-sections -fdata-sections -Wl,--gc-sections \
  -DSEMANTIC_JSON_MAX_NODES=2048 -DSEMANTIC_JSON_MAX_DEPTH=16 \
  -I payload/source -I payload/source/webui \
  -I build/tmp/bearssl-0.6/inc -I build/tmp/bearssl-0.6/src -o "$TMP/plugin-service" \
  payload/source/plugins/ingress.c payload/source/plugins/supervisor.c \
  payload/source/plugins/package.c payload/source/plugins/wire.c \
  payload/source/plugins/store.c payload/source/plugins/proto.c \
  payload/source/plugins/vault.c payload/source/plugins/broker.c \
  payload/source/plugins/fetch.c payload/source/plugins/fetch_policy.c \
  payload/source/webui/semjson.c \
  $(find build/tmp/bearssl-0.6/src -name '*.c' | LC_ALL=C sort)
chmod +x "$TMP/plugin-service"

docker run --rm --name "wii-jail-$$" \
  --cap-add SYS_ADMIN --cap-add NET_RAW --security-opt seccomp=unconfined --security-opt apparmor=unconfined \
  -v "$ROOT":/repo:ro -v "$TMP":/test:ro \
  debian:bookworm-slim sh -c '
    set -eu
    apt-get update -qq >/dev/null 2>&1
    apt-get install -y -qq qemu-user-static build-essential python3 >/dev/null 2>&1
    cd /repo
    cc -std=gnu11 -O1 -static \
      -DSEMANTIC_JSON_MAX_NODES=2048 -DSEMANTIC_JSON_MAX_DEPTH=16 \
      -DWII_FAKE_JAIL_CHECK=1 -DWII_FAKE_REQUIRE_RO_SDP=1 \
      -ffunction-sections -fdata-sections -Wl,--gc-sections \
      -I payload/source -I payload/source/plugins -I payload/source/webui \
      -o /tmp/wii-worker-jail payload/source/wii_worker.c \
      payload/source/wii_radio.c payload/source/wii_tables.c \
      payload/source/wii_store.c tools/wii/fake_linux.c \
      payload/source/plugins/wire.c payload/source/webui/semjson.c
    cc -static -Os -o /tmp/compat-worker tools/plugins/compat_worker.c
    cc -static -Os -o /tmp/fixture-worker tools/plugins/fixture_worker.c
    python3 /repo/tools/wii/jail_test.py --worker /tmp/wii-worker-jail \
      qemu-mips-static /test/plugin-service
    python3 /repo/tools/plugins/test_compat.py --worker /tmp/compat-worker \
      qemu-mips-static /test/plugin-service
    python3 /repo/tools/plugins/test_compat_faults.py --worker /tmp/fixture-worker \
      qemu-mips-static /test/plugin-service
  '
