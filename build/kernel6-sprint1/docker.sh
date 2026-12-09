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
args=(--rm -v "$HERE:/k6s1b" -v "$DL:/dl" -v "${WORKVOL:-k6s1b-work}:/work" -e DL=/dl -e WORK=/work
      -e OUT_DIR=/k6s1b/out -e BACKUP=/backup -e EXTRA_CONFIG="${EXTRA_CONFIG:-}" -e LZMA_EXTRA="${LZMA_EXTRA:-}" -w /k6s1b)
[ -d "$BACKUP" ] && args+=(-v "$BACKUP:/backup:ro")
exec docker run "${args[@]}" "$IMAGE" bash "$@"
