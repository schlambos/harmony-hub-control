#!/bin/sh
# Shared codex_ble recipe for repin.sh and build_harmony_tools_kali.sh.
# The caller verifies Zig before passing its path and the output path.
set -eu
ZIG=$1
OUT=$2
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
SRC="$HERE/../payload/source/codex_ble"
NIMBLE_TAG=nimble_1_8_0_tag
NIMBLE_SHA256=e12534499f30739a582020f17bd594186e7dc6b7f2d9a03d6b37c34c907590ad
TARBALL="$HERE/tmp/nimble-1.8.0.tar.gz"
URL="https://github.com/apache/mynewt-nimble/archive/refs/tags/$NIMBLE_TAG.tar.gz"

mkdir -p "$HERE/tmp"
WORK=$(mktemp -d "$HERE/tmp/codex-ble.XXXXXX")
trap 'rm -rf "$WORK"' EXIT
if [ ! -f "$TARBALL" ]; then
  if command -v curl >/dev/null 2>&1; then
    curl -fsSL "$URL" -o "$WORK/nimble.tar.gz"
  else
    wget -q -O "$WORK/nimble.tar.gz" "$URL"
  fi
  mv "$WORK/nimble.tar.gz" "$TARBALL"
fi
if command -v sha256sum >/dev/null 2>&1; then
  hash=$(sha256sum "$TARBALL")
else
  hash=$(shasum -a 256 "$TARBALL")
fi
if [ "${hash%% *}" != "$NIMBLE_SHA256" ]; then
  echo "error: NimBLE tarball SHA-256 mismatch (found ${hash%% *}, expected $NIMBLE_SHA256)" >&2
  exit 1
fi
tar -C "$WORK" -xzf "$TARBALL"
cd "$WORK"
n="mynewt-nimble-$NIMBLE_TAG"

# Apache Mynewt NimBLE host-only (Linux NPL, socket HCI, bundled TinyCrypt).
# The Linux event queue uses std::list and needs the C++ driver.
"$ZIG" c++ -target mips-linux-musleabi -Os -static -fno-exceptions -fno-rtti \
  -D_GNU_SOURCE -D__WORDSIZE=32 -I"$SRC" \
  -I"$n/porting/npl/linux/include" -I"$n/nimble/include" -I"$n/porting/nimble/include" \
  -c "$n/porting/npl/linux/src/os_eventq.cc" -o codex_ble_os_eventq.o
"$ZIG" c++ -target mips-linux-musleabi -Os -static -fno-exceptions -fno-rtti \
  -c "$SRC/cxx_new.cc" -o codex_ble_cxx_new.o
# shellcheck disable=SC2046
"$ZIG" cc -target mips-linux-musleabi -Os -static -s "-Wl,-T,$HERE/discard-mips-pdr.ld" \
  -ffunction-sections -fdata-sections -Wl,--gc-sections \
  -D_GNU_SOURCE -D__WORDSIZE=32 -I"$SRC" \
  -I"$n/porting/npl/linux/include" -I"$n/nimble/transport/socket/include" \
  -I"$n/nimble/include" -I"$n/nimble/host/include" \
  -I"$n/nimble/host/services/gap/include" -I"$n/nimble/host/services/gatt/include" \
  -I"$n/nimble/host/store/ram/include" -I"$n/nimble/host/util/include" \
  -I"$n/nimble/transport/include" -I"$n/porting/nimble/include" -I"$n/ext/tinycrypt/include" \
  -o "$OUT" "$SRC/codex_ble.c" "$SRC/ble_bonds.c" \
  $(find "$n/porting/nimble/src" "$n/nimble/host/src" "$n/nimble/host/util/src" \
         "$n/nimble/host/services/gap/src" "$n/nimble/host/services/gatt/src" \
         "$n/nimble/host/store/ram/src" "$n/nimble/transport/src" \
         "$n/nimble/transport/socket/src" "$n/porting/npl/linux/src" \
         "$n/ext/tinycrypt/src" -name '*.c' \
    | grep -v -e hal_timer -e os_cputime | LC_ALL=C sort) \
  codex_ble_os_eventq.o codex_ble_cxx_new.o -lpthread
