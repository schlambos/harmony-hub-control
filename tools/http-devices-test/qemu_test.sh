#!/bin/sh
# Disposable QEMU + production-jail harness for com.melodious.http.
# Builds the exact MPK worker and test service with pinned Zig 0.16.0, then runs
# everything in one removed Docker container. No hub or physical device is
# contacted. The veth and fake plug exist only inside that container.
set -eu
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)
ZIG=${OFFICIAL_ZIG:-$HOME/Repos/harmony/toolchains/zig-aarch64-macos-0.16.0/zig}
[ -x "$ZIG" ] || ZIG=$(command -v zig)
[ -x "$ZIG" ] || { echo "no Zig found; set OFFICIAL_ZIG" >&2; exit 1; }
[ "$("$ZIG" version)" = "0.16.0" ] || { echo "HTTP plugin builds require Zig 0.16.0" >&2; exit 1; }
mkdir -p "$ROOT/build/tmp"
TMP=$(mktemp -d "$ROOT/build/tmp/http-plugin-qemu.XXXXXX")
trap 'rm -rf "$TMP"' EXIT HUP INT TERM
OFFICIAL_ZIG="$ZIG" sh "$ROOT/tools/plugins/build_plugin.sh" com.melodious.http payload/source/http_worker.c \
  --minor 2 "$TMP/com.melodious.http.mpk"
OFFICIAL_ZIG="$ZIG" sh "$ROOT/tools/plugins/build_test_service.sh" "$TMP/plugin-service-test"
python3 - "$TMP" <<'PY'
from pathlib import Path
import sys
root = Path(sys.argv[1])
data = (root / "com.melodious.http.mpk").read_bytes()
assert data[:4] == b"MPK1"
manifest_len = int.from_bytes(data[4:8], "big")
worker = root / "http-worker-mips"
worker.write_bytes(data[8 + manifest_len:])
worker.chmod(0o555)
PY
chmod +x "$TMP/plugin-service-test"
sh "$ROOT/tools/http-devices-test/projection_test.sh"

docker run --rm --name "mh-http-qemu-$$" \
  --cap-add NET_ADMIN --cap-add SYS_ADMIN \
  --security-opt apparmor=unconfined --security-opt seccomp=unconfined \
  -v "$ROOT":/repo:ro -v "$TMP":/tmp/http-harness:ro \
  -e MELODIOUS_TEST_EXEC_WRAPPER=/usr/bin/qemu-mips-static \
  debian:bookworm-slim sh -c '
    set -eu
    apt-get update -qq >/dev/null
    apt-get install -y -qq --no-install-recommends \
      python3 qemu-user-static gcc libc6-dev iproute2 >/dev/null
    sdk=/repo/payload/source/plugins/sdk
    cc -static -Os -Wall -Wextra -Werror -DWORKER_PROTOCOL_MINOR=2 /repo/payload/source/http_worker.c \
      "$sdk/worker_util.c" "$sdk/worker_json.c" "$sdk/worker_runtime.c" -o /tmp/http-worker-native
    cc -static -Os -w -o /tmp/plugin-fixture /repo/tools/plugins/fixture_worker.c
    cc -static -Os -w -o /tmp/compat-worker /repo/tools/plugins/compat_worker.c

    # HTTP-specific behavior first, so an unrelated fixture flake cannot hide it.
    . /repo/tools/http-devices-test/namespace.sh
    trap http_namespace_stop EXIT
    http_namespace_start
    python3 /repo/tools/http-devices-test/jail_test.py --test-service \
      --worker /tmp/http-harness/http-worker-mips \
      qemu-mips-static /tmp/http-harness/plugin-service-test
    python3 /repo/tools/http-devices-test/jail_test.py \
      --worker /tmp/http-worker-native \
      qemu-mips-static /repo/payload/bin/plugin-service
    http_namespace_stop
    trap - EXIT

    # Existing framework compat, vault, lease and fault suites.
    python3 /repo/tools/plugins/test_compat.py --worker /tmp/compat-worker \
      qemu-mips-static /repo/payload/bin/plugin-service
    python3 /repo/tools/plugins/test_compat_faults.py --worker /tmp/plugin-fixture \
      qemu-mips-static /repo/payload/bin/plugin-service
  '
