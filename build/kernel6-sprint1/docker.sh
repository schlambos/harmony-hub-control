#!/bin/bash
# Run build.sh / qemu/qemu_test.sh in the pinned Linux build image (Dockerfile), from macOS or
# Linux. The flash backup is mounted read-only; the kernel work tree lives in a Docker volume
# (k6s1b-work; WORKVOL=name keeps a second tree so two builds never share one).
#   docker.sh build.sh all
#   BACKUP=~/Repos/harmony/hub2-flash-backup-2026-12-05 docker.sh qemu/qemu_test.sh all
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
IMAGE=harmony-k6s1b:2
DL="${DL:-$HOME/kbuild6}"
BACKUP="${BACKUP:-$HOME/Repos/harmony/hub2-flash-backup-2026-12-05}"
docker image inspect "$IMAGE" > /dev/null 2>&1 || docker build -t "$IMAGE" "$HERE"
mkdir -p "$DL" "$HERE/out"
# Stage the payload inputs the QEMU gates read from out/ (ble's codex_ble and
# wifi5g's two product scripts). Only this tree is mounted at /k6s1b, so a
# repo-relative payload/ path does not exist inside the container; docker.sh
# runs on the host, where payload/ is two levels up. Fail loudly here if a
# payload script is missing, rather than let a gate discover it inside. A
# standalone copy of this tree (no payload/ beside it) skips staging, and
# the gates then fail loudly on the missing staged input.
REPO_ROOT="$(cd "$HERE/../.." && pwd)"
if [ -d "$REPO_ROOT/payload/scripts" ]; then
    for f in usb_port_service.sh recovery_ap.sh init.sh rcS.local dropbear dropbearkey \
             codex_breadcrumb.sh offline_egress_guard.sh hubd_service.sh matter_usb.sh \
             ble_service.sh bundled_plugins.sh usb_eth_service.sh netservicestarter.lua; do
        [ -f "$REPO_ROOT/payload/scripts/$f" ] || { echo "docker.sh: missing staged input $REPO_ROOT/payload/scripts/$f" >&2; exit 1; }
        cp "$REPO_ROOT/payload/scripts/$f" "$HERE/out/$f"
    done
    # The layout-r Hub 1 budget overlays the full mtd4 payload inventory, so
    # the installer's /pkg Lua files and every /data/codex/bin binary are
    # staged too, plus the first-party plugin packages it installs.
    for f in activity/codexactivity.lua mqtt/codexmqtt.lua; do
        [ -f "$REPO_ROOT/payload/$f" ] || { echo "docker.sh: missing staged input $REPO_ROOT/payload/$f" >&2; exit 1; }
        cp "$REPO_ROOT/payload/$f" "$HERE/out/$(basename "$f")"
    done
    for b in codex_ble dropbearmulti codex_webui plugin-service codex_dhcpd codex_portal \
             codex_hbus codex_hal_ltcp codex_bthid_keyboard codex_bt_pair_agent \
             codex_hubd codex_usbeth melodious-usbd; do
        [ -f "$REPO_ROOT/payload/bin/$b" ] || { echo "docker.sh: missing staged input $REPO_ROOT/payload/bin/$b" >&2; exit 1; }
        cp "$REPO_ROOT/payload/bin/$b" "$HERE/out/$b"
    done
    mkdir -p "$HERE/out/plugins-budget-bundled"
    cp "$REPO_ROOT"/payload/plugins/*.mpk "$HERE/out/plugins-budget-bundled/" 2>/dev/null || true
    # The slim root's own BusyBox: the complete 1.37 build, with its applet
    # link list. The QEMU gates run hub scripts on this binary, never on the
    # recovery BusyBox or a test-staged busybox-extra.
    [ -f "$REPO_ROOT/build/output/busybox" ] || {
        echo "docker.sh: missing $REPO_ROOT/build/output/busybox (run build/build_harmony_tools_kali.sh first)" >&2; exit 1; }
    cp "$REPO_ROOT/build/output/busybox" "$HERE/out/busybox"
    cp "$REPO_ROOT/third_party/busybox-1.37.0/applets.txt" "$HERE/out/applets.txt"
    cp "$REPO_ROOT/payload/bin/dropbearmulti" "$HERE/out/qemu-dropbearmulti"
fi
args=(--rm -v "$HERE:/k6s1b" -v "$DL:/dl" -v "${WORKVOL:-k6s1b-work}:/work" -e DL=/dl -e WORK=/work
      -e OUT_DIR=/k6s1b/out -e BACKUP=/backup -e EXTRA_CONFIG="${EXTRA_CONFIG:-}" -e LZMA_EXTRA="${LZMA_EXTRA:-}" -w /k6s1b)
[ -d "$BACKUP" ] && args+=(-v "$BACKUP:/backup:ro")
# qemu_test.sh budget measures a second hub's mtd4 (a full Hub 1 configuration). Its flash
# backup is only mounted when the caller names one; the gate fails loudly without it.
[ -n "${HUB1_BACKUP:-}" ] && args+=(-v "$HUB1_BACKUP:/hub1backup:ro" -e HUB1_BACKUP=/hub1backup)
exec docker run "${args[@]}" "$IMAGE" bash "$@"
