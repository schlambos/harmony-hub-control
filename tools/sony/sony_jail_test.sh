#!/bin/sh
# The Sony worker under the production jail (shipped plugin-service, chroot,
# unprivileged UID), like the webOS jail test in CI. Needs root (the
# privilege drop), a static host build of the worker and qemu-mips for the
# shipped MIPS supervisor; skips cleanly without them.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
qemu=$(command -v qemu-mips-static || command -v qemu-mips || true)
if [ "$(id -u)" != "0" ] || [ -z "$qemu" ]; then
  echo "sony_jail_test: skipped (needs root and qemu-mips)"
  exit 0
fi
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT INT TERM
cc -static -Os -o "$out/sony-worker" "$root/payload/source/sony_worker.c"
python3 -I "$here/sony_jail_test.py" --worker "$out/sony-worker" \
  "$qemu" "$root/payload/bin/plugin-service"
