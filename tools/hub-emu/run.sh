#!/bin/sh
# hub-emu bring-up: seed -> (re)build MIPS binaries if needed -> docker image
# -> container. Requires: zig, docker (colima), node (PATH or bundled runtime).
set -eu

HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/../.." && pwd)
NODE=${NODE:-$(command -v node || echo node)}
REBUILD=${1:-}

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
        -I payload/source -I payload/source/webui -o "$HERE/build/codex_webui.mips" $(cat payload/source/webui/SOURCES))
    (cd "$REPO" && zig cc -target mips-linux-musleabi -mcpu=mips32 -Os -static -s -Wl,-T,build/discard-mips-pdr.ld \
        -I payload/source/webui \
        -o "$HERE/build/codex_hbus.mips" payload/source/codex_hbus.c payload/source/webui/hub_hbus.c)
    (cd "$REPO" && zig cc -target mips-linux-musleabi -Os -static -s -Wl,-T,build/discard-mips-pdr.ld \
        -I payload/source/webui \
        -o "$HERE/build/codex_hubd.mips" payload/source/codex_hubd.c payload/source/webui/hub_hbus.c \
        payload/source/webui/hub_ltcp.c)
fi
if [ "$REBUILD" = "--rebuild" ] || [ ! -f "$HERE/build/plugin-service.mips" ]; then
    (cd "$REPO" && zig cc -target mips-linux-musleabi -Os -static -s -Wl,-T,build/discard-mips-pdr.ld \
        -ffunction-sections -fdata-sections -Wl,--gc-sections \
        -DSEMANTIC_JSON_MAX_NODES=2048 -DSEMANTIC_JSON_MAX_DEPTH=16 -o "$HERE/build/plugin-service.mips" \
        payload/source/plugins/ingress.c payload/source/plugins/supervisor.c payload/source/plugins/package.c \
        payload/source/plugins/wire.c payload/source/plugins/store.c payload/source/plugins/proto.c \
        payload/source/plugins/vault.c payload/source/plugins/broker.c payload/source/webui/semjson.c)
fi
file "$HERE/build/codex_webui.mips" | grep -q "ELF 32-bit MSB.*MIPS" || {
    echo "codex_webui.mips is not a MIPS32 BE binary" >&2
    exit 1
}

echo "== docker image =="
docker build -t hub-emu -f "$HERE/docker/Dockerfile" "$HERE"

echo "== container =="
docker rm -f hub-emu >/dev/null 2>&1 || true
# Docker provisions the small fixed-size /mnt/data tmpfs; --cap-add SYS_ADMIN
# lets the entrypoint bind-mount /data over it (Step 4A QA only).
docker run -d --name hub-emu \
    --cap-add SYS_ADMIN \
    --security-opt apparmor=unconfined \
    --tmpfs /mnt/data:rw,exec,size=16m,mode=0755 \
    -p 127.0.0.1:8788:8080 \
    -p 127.0.0.1:8789:8089 \
    hub-emu >/dev/null

printf "waiting for the real backend"
i=0
while [ "$i" -lt 60 ]; do
    if curl -sf -o /dev/null http://127.0.0.1:8788/api/activity-state; then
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
docker logs hub-emu >&2
exit 1
