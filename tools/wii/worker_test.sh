#!/bin/sh
# Host protocol/fake-HCI tests and worker IPC/vault tests for com.melodious.wii.
# No Bluetooth adapter, hub, console or network is used. When the pinned Zig
# and a MIPS QEMU are present, the IPC suite also runs against the static
# big-endian MIPS worker under QEMU.
set -eu
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)
OUT=$(mktemp -d "${TMPDIR:-/tmp}/wii-worker-test.XXXXXX")
trap 'rm -rf "$OUT"' EXIT HUP INT TERM
cd "$ROOT"

GC=-Wl,--gc-sections
if [ "$(uname -s)" = Darwin ]; then GC=-Wl,-dead_strip; fi
CFLAGS="-std=gnu11 -O1 -g -Wall -Wextra -Werror -DSEMANTIC_JSON_MAX_NODES=2048 -DSEMANTIC_JSON_MAX_DEPTH=16 -ffunction-sections -fdata-sections"
INCLUDES="-I payload/source -I payload/source/plugins -I payload/source/webui"

# shellcheck disable=SC2086
${CC:-cc} $CFLAGS $INCLUDES -o "$OUT/protocol_test" \
  tools/wii/protocol_test.c payload/source/wii_radio.c \
  payload/source/wii_tables.c payload/source/wii_store.c
"$OUT/protocol_test"

# shellcheck disable=SC2086
${CC:-cc} $CFLAGS $INCLUDES "$GC" -o "$OUT/wii_worker_fake" \
  payload/source/wii_worker.c payload/source/wii_radio.c \
  payload/source/wii_tables.c payload/source/wii_store.c tools/wii/fake_linux.c \
  payload/source/plugins/wire.c payload/source/webui/semjson.c
python3 -I "$HERE/worker_test.py" --worker "$OUT/wii_worker_fake"

ZIG=${OFFICIAL_ZIG:-$(command -v zig || true)}
QEMU=$(command -v qemu-mips-static || command -v qemu-mips || true)
if [ -n "$ZIG" ] && [ -n "$QEMU" ]; then
  echo "wii_worker_test: running IPC/vault suite on MIPS under $QEMU"
  # shellcheck disable=SC2086
  "$ZIG" cc -target mips-linux-musleabi -std=gnu11 -Os -static -s \
    -DSEMANTIC_JSON_MAX_NODES=2048 -DSEMANTIC_JSON_MAX_DEPTH=16 \
    -ffunction-sections -fdata-sections $INCLUDES \
    -Wl,-T,build/discard-mips-pdr.ld -Wl,--gc-sections \
    -o "$OUT/wii_worker_mips" payload/source/wii_worker.c \
    payload/source/wii_radio.c payload/source/wii_tables.c \
    payload/source/wii_store.c tools/wii/fake_linux.c \
    payload/source/plugins/wire.c payload/source/webui/semjson.c
  cat > "$OUT/wii_worker_qemu" <<EOF
#!/bin/sh
exec "$QEMU" "$OUT/wii_worker_mips" "\$@"
EOF
  chmod +x "$OUT/wii_worker_qemu"
  python3 -I "$HERE/worker_test.py" --worker "$OUT/wii_worker_qemu"
else
  echo "wii_worker_test: MIPS/QEMU rerun skipped (zig or qemu-mips not found)"
fi
