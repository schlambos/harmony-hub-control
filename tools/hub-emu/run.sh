#!/bin/sh
# hub-emu bring-up: seed -> (re)build MIPS binaries if needed -> docker image
# -> container. Requires: zig, docker (colima), node (PATH or bundled runtime).
set -eu

HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/../.." && pwd)
NODE=${NODE:-$(command -v node || echo node)}
REBUILD=${1:-}
# A second copy can run beside the first (other work may be using "hub-emu"):
#   HUB_EMU_NAME=w5-hub-emu HUB_EMU_API=8798 HUB_EMU_CTRL=8799 tools/hub-emu/run.sh
NAME=${HUB_EMU_NAME:-hub-emu}
API_PORT=${HUB_EMU_API:-8788}
CTRL_PORT=${HUB_EMU_CTRL:-8789}

echo "== seed from webui-sim fixture =="
"$NODE" "$HERE/make-seed.mjs"

mkdir -p "$HERE/build"
if [ "$REBUILD" = "--pinned" ]; then
    python3 "$REPO/tools/ci/verify_pins.py"
    for bin in codex_webui codex_hbus codex_hubd plugin-service; do
        cp "$REPO/payload/bin/$bin" "$HERE/build/$bin.mips"
    done
elif [ ! -f "$HERE/build/codex_webui.mips" ] || [ "$REBUILD" = "--rebuild" ]; then
    sh "$REPO/tools/embed_activity_ui.sh"
    echo "== cross-compiling real binaries (MIPS32 BE, production recipe) =="
    (cd "$REPO" && zig cc -target mips-linux-musleabi -Os -static -s -Wl,-T,build/discard-mips-pdr.ld \
        -I payload/source/common -I payload/source -I payload/source/webui \
        -o "$HERE/build/codex_webui.mips" $(cat payload/source/webui/SOURCES))
    (cd "$REPO" && zig cc -target mips-linux-musleabi -mcpu=mips32 -Os -static -s -Wl,-T,build/discard-mips-pdr.ld \
        -I payload/source/webui \
        -o "$HERE/build/codex_hbus.mips" payload/source/codex_hbus.c payload/source/webui/hub_hbus.c)
    (cd "$REPO" && zig cc -target mips-linux-musleabi -Os -static -s -Wl,-T,build/discard-mips-pdr.ld \
        -I payload/source/common -I payload/source -I payload/source/webui \
        -o "$HERE/build/codex_hubd.mips" payload/source/codex_hubd.c payload/source/webui/hub_hbus.c \
        payload/source/webui/hub_ltcp.c payload/source/common/hub_io.c \
        payload/source/common/hub_ltcp_wire.c)
fi
if [ "$REBUILD" = "--rebuild" ] || [ ! -f "$HERE/build/plugin-service.mips" ]; then
    # The TEST build (-DPLUGIN_TEST_NO_CHROOT): qemu-user cannot execve a MIPS worker
    # inside the production chroot, so hub-emu starts workers in the same root. The
    # shipped plugin-service has no such switch (tools/plugins/test_no_test_switch.py).
    OFFICIAL_ZIG=${OFFICIAL_ZIG:-zig} sh "$REPO/tools/plugins/build_test_service.sh" "$HERE/build/plugin-service.mips"
fi
# Build the real conversion packages beside the stack, not in payload/. The
# fake TV and the record the real 2.x writer made for a webOS TV sit beside them.
if [ "$REBUILD" = "--rebuild" ] || [ ! -f "$HERE/build/com.melodious.webos.mpk" ] || [ ! -f "$HERE/build/com.melodious.androidtv.mpk" ]; then
    CONVERSION_ENV=$(sh "$REPO/tools/repin.sh" --ensure-conversion-toolchains)
    CONV_ZIG=$(printf '%s\n' "$CONVERSION_ENV" | sed -n 's/^OFFICIAL_ZIG=//p')
    CONV_BEARSSL=$(printf '%s\n' "$CONVERSION_ENV" | sed -n 's/^BEARSSL=//p')
    [ -n "$CONV_ZIG" ] && [ -n "$CONV_BEARSSL" ] || {
        echo "error: tools/repin.sh --ensure-conversion-toolchains did not return OFFICIAL_ZIG and BEARSSL" >&2
        exit 1
    }
fi
if [ "$REBUILD" = "--rebuild" ] || [ ! -f "$HERE/build/com.melodious.webos.mpk" ]; then
    (cd "$REPO" && OFFICIAL_ZIG="$CONV_ZIG" BEARSSL_DIR="${BEARSSL:-$CONV_BEARSSL}" \
        sh tools/plugins/build_plugin.sh com.melodious.webos payload/source/webos_worker.c \
        --bearssl "$HERE/build/com.melodious.webos.mpk")
fi
if [ "$REBUILD" = "--rebuild" ] || [ ! -f "$HERE/build/com.melodious.androidtv.mpk" ]; then
    (cd "$REPO" && OFFICIAL_ZIG="$CONV_ZIG" BEARSSL_DIR="${BEARSSL:-$CONV_BEARSSL}" \
        sh tools/plugins/build_plugin.sh com.melodious.androidtv payload/source/androidtv_worker.c \
        --bearssl "$HERE/build/com.melodious.androidtv.mpk")
fi
cp "$REPO/tools/webos/fake_webos_tv.py" "$HERE/build/fake_webos_tv.py"
file "$HERE/build/codex_webui.mips" | grep -q "ELF 32-bit MSB.*MIPS" || {
    echo "codex_webui.mips is not a MIPS32 BE binary" >&2
    exit 1
}

echo "== docker image =="
docker build -t "$NAME" -f "$HERE/docker/Dockerfile" "$HERE"

echo "== container =="
docker rm -f "$NAME" >/dev/null 2>&1 || true
# Docker provisions the small fixed-size /mnt/data tmpfs; --cap-add SYS_ADMIN
# lets the entrypoint bind-mount /data over it (Step 4A QA only).
docker run -d --name "$NAME" \
    --cap-add SYS_ADMIN \
    --security-opt apparmor=unconfined \
    --tmpfs /mnt/data:rw,exec,size=16m,mode=0755 \
    -p "127.0.0.1:$API_PORT:8080" \
    -p "127.0.0.1:$CTRL_PORT:8089" \
    "$NAME" >/dev/null

printf "waiting for the real backend"
i=0
while [ "$i" -lt 60 ]; do
    if curl -sf -o /dev/null http://127.0.0.1:$API_PORT/api/activity-state; then
        echo " — up."
        echo
        echo "1:1 hub API : http://127.0.0.1:8788 (real codex_webui, MIPS under qemu)"
        echo "control     : http://127.0.0.1:8789 (reset/events/status + retention fixtures)"
        echo "front-end   : $NODE $HERE/dev-proxy.mjs   ->  http://127.0.0.1:8787/#control"
        exit 0
    fi
    printf "."
    i=$((i + 1))
    sleep 1
done
echo " backend did not come up; container logs:" >&2
docker logs "$NAME" >&2
exit 1
