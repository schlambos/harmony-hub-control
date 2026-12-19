#!/bin/sh
# The Denon plugin under the real supervisor, in a disposable Docker
# container: builds the TEST plugin-service and a temporary MPK from the
# retained worker and manifest, then runs tools/denon/supervisor_test.py as
# root. Only the container's loopback and its own /data/codex are touched; the
# container and temporary files are removed afterwards. The fake binds the
# real ports 23/80/1255 inside the container, so no worker test overrides are
# involved.
#
#   sh tools/denon/supervisor_test.sh
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
zig=${OFFICIAL_ZIG:-$HOME/Repos/harmony/toolchains/zig-aarch64-macos-0.16.0/zig}
[ -x "$zig" ] || zig=$(command -v zig)
: "${zig:?no zig found; set OFFICIAL_ZIG}"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT HUP INT TERM
service=$work/plugin-service-test
mpk=$work/com.melodious.denon.mpk
OFFICIAL_ZIG="$zig" sh "$root/tools/plugins/build_test_service.sh" "$service"
OFFICIAL_ZIG="$zig" PDR_LD="$root/build/discard-mips-pdr.ld" \
  sh "$root/tools/plugins/build_plugin.sh" com.melodious.denon payload/source/denon_worker.c \
  --http --ssdp "$mpk"
chmod +x "$service"
docker run --rm \
  -v "$root":/repo:ro \
  -v "$service":/tmp/plugin-service-test:ro \
  -v "$mpk":/tmp/plugin.mpk:ro \
  -e MELODIOUS_TEST_EXEC_WRAPPER=/usr/bin/qemu-mips-static \
  python:3-slim sh -c '
    apt-get update -qq >/dev/null 2>&1 && apt-get install -y -qq qemu-user-static >/dev/null 2>&1
    python3 /repo/tools/denon/supervisor_test.py qemu-mips-static /tmp/plugin-service-test \
      /tmp/plugin.mpk
  '
