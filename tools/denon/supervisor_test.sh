#!/bin/sh
# The Denon plugin under the real supervisor, in a disposable Docker
# container: builds the TEST plugin-service
# (tools/plugins/build_test_service.sh) with the pinned Zig, then runs
# tools/denon/supervisor_test.py as root against the committed MPK. Only
# the container's loopback and its own /data/codex are touched; the
# container (and its image layer) is removed afterwards. The fake binds
# the real ports 23/80/1255 inside the container, so no worker test
# overrides are involved.
#
#   sh tools/denon/supervisor_test.sh
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
zig=${OFFICIAL_ZIG:-$HOME/Repos/harmony/toolchains/zig-aarch64-macos-0.16.0/zig}
[ -x "$zig" ] || zig=$(command -v zig)
: "${zig:?no zig found; set OFFICIAL_ZIG}"
service=$(mktemp -d)/plugin-service-test
OFFICIAL_ZIG="$zig" sh "$root/tools/plugins/build_test_service.sh" "$service"
chmod +x "$service"
docker run --rm \
  -v "$root":/repo:ro \
  -v "$service":/tmp/plugin-service-test:ro \
  -e MELODIOUS_TEST_EXEC_WRAPPER=/usr/bin/qemu-mips-static \
  python:3-slim sh -c '
    apt-get update -qq >/dev/null 2>&1 && apt-get install -y -qq qemu-user-static >/dev/null 2>&1
    python3 /repo/tools/denon/supervisor_test.py qemu-mips-static /tmp/plugin-service-test \
      /repo/payload/plugins/com.melodious.denon.mpk
  '
