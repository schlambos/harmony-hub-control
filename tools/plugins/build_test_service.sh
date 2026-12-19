#!/bin/sh
# Build the TEST-ONLY plugin-service: payload/source/plugins with
# -DPLUGIN_TEST_NO_CHROOT, which starts workers in the same root, as the same
# user, without the resource limits (supervisor.c explains why: qemu-user cannot
# execve a MIPS program inside a chroot). It is used only by tools/hub-emu, to
# run a real MIPS worker under the real supervisor. Nothing in payload/, no
# installer and no release ever contains it; tools/plugins/test_no_test_switch.py
# proves the shipped plugin-service has no trace of the switch.
#
#   OFFICIAL_ZIG=zig sh tools/plugins/build_test_service.sh OUT [TEST_ROOTS.h]
#
# With a TEST_ROOTS.h (from gen_fetch_roots.py --pem TEST_CA.pem) the repository
# fetch (plugins/fetch.c) trusts that CA instead of the embedded GitHub roots and
# reads its clock and time limits from MELODIOUS_FETCH_TEST_* variables
# (PLUGIN_FETCH_TEST_ROOTS). The shipped plugin-service has neither.
set -eu
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
REPO_ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)
test "$#" -ge 1 && test "$#" -le 2 || { echo "usage: $0 OUT [TEST_ROOTS.h]" >&2; exit 2; }
cd "$REPO_ROOT"
BEARSSL=${BEARSSL:-build/tmp/bearssl-0.6}
if [ ! -f "$BEARSSL/inc/bearssl.h" ]; then
  # The pinned tarball, as tools/repin.sh's ensure_bearssl unpacks it.
  TARBALL=
  for t in build/tmp/bearssl-0.6.tar.gz "$HOME/.cache/melodious-toolchains/bearssl-0.6.tar.gz" \
           "$HOME/Repos/harmony/harmony-hub-control/build/tmp/bearssl-0.6.tar.gz"; do
    test -f "$t" && TARBALL=$t && break
  done
  test -n "$TARBALL" || { echo "BearSSL 0.6 not found at $BEARSSL; run sh tools/repin.sh plugin-service once to fetch it" >&2; exit 2; }
  SUM=$(if command -v sha256sum >/dev/null 2>&1; then sha256sum "$TARBALL"; else shasum -a 256 "$TARBALL"; fi | awk '{print $1}')
  test "$SUM" = 6705bba1714961b41a728dfc5debbe348d2966c117649392f8c8139efc83ff14 || { echo "BearSSL tarball SHA-256 mismatch: $SUM" >&2; exit 2; }
  mkdir -p build/tmp
  tar -C build/tmp -xzf "$TARBALL"
fi
ROOTS=""
if [ "$#" -eq 2 ]; then
  case "$2" in /*) ROOTS=$2 ;; *) ROOTS=$(pwd)/$2 ;; esac
  ROOTS="-DPLUGIN_FETCH_TEST_ROOTS=\"$ROOTS\""
fi
# shellcheck disable=SC2046,SC2086
"${OFFICIAL_ZIG:-zig}" cc -target mips-linux-musleabi -Os -static -s -Wl,-T,build/discard-mips-pdr.ld \
  -ffunction-sections -fdata-sections -Wl,--gc-sections \
  -DSEMANTIC_JSON_MAX_NODES=2048 -DSEMANTIC_JSON_MAX_DEPTH=16 -DPLUGIN_TEST_NO_CHROOT=1 $ROOTS \
  -I payload/source -I payload/source/webui -I "$BEARSSL/inc" -I "$BEARSSL/src" -o "$1" \
  payload/source/plugins/ingress.c payload/source/plugins/supervisor.c payload/source/plugins/package.c \
  payload/source/plugins/wire.c payload/source/plugins/store.c payload/source/plugins/proto.c \
  payload/source/plugins/vault.c payload/source/plugins/broker.c \
  payload/source/plugins/fetch.c payload/source/plugins/fetch_policy.c payload/source/webui/semjson.c \
  $(find "$BEARSSL/src" -name '*.c' | LC_ALL=C sort)
