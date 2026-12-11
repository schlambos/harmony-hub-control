#!/bin/sh
# Build the TEST-ONLY plugin-service: payload/source/plugins with
# -DPLUGIN_TEST_NO_CHROOT, which starts workers in the same root, as the same
# user, without the resource limits (supervisor.c explains why: qemu-user cannot
# execve a MIPS program inside a chroot). It is used only by tools/hub-emu, to
# run a real MIPS worker under the real supervisor. Nothing in payload/, no
# installer and no release ever contains it; tools/plugins/test_no_test_switch.py
# proves the shipped plugin-service has no trace of the switch.
#
#   OFFICIAL_ZIG=zig sh tools/plugins/build_test_service.sh OUT
set -eu
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
REPO_ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)
test "$#" -eq 1 || { echo "usage: $0 OUT" >&2; exit 2; }
cd "$REPO_ROOT"
"${OFFICIAL_ZIG:-zig}" cc -target mips-linux-musleabi -Os -static -s -Wl,-T,build/discard-mips-pdr.ld \
  -ffunction-sections -fdata-sections -Wl,--gc-sections \
  -DSEMANTIC_JSON_MAX_NODES=2048 -DSEMANTIC_JSON_MAX_DEPTH=16 -DPLUGIN_TEST_NO_CHROOT=1 \
  -I payload/source -I payload/source/webui -o "$1" \
  payload/source/plugins/ingress.c payload/source/plugins/supervisor.c payload/source/plugins/package.c \
  payload/source/plugins/wire.c payload/source/plugins/store.c payload/source/plugins/proto.c \
  payload/source/plugins/vault.c payload/source/plugins/broker.c payload/source/webui/semjson.c
