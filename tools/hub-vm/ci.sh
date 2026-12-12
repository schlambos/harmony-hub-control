#!/bin/sh
# hub-vm CI gate (tools/ci/run_suites.sh entry "hub-vm").
#
# The virtual hub needs Hub 1's flash dump and a locally built kernel,
# neither of which exists in CI (firmware is never committed). Without
# them this prints SKIP and exits 0, like tools/engine-boot-test. With
# them it runs the boot-only check (check.sh --skip-install: boot to the
# web UI, SSH inventory, reboot survival) — the install stages stay a
# manual/pre-release step (check.sh without --skip-install).
set -u

HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
REPO_ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)

FLASH_DIR=""
for candidate in "${HUB1_FLASH_DIR:-}" "$REPO_ROOT/../hub1-flash-backup-2026-12-07" \
                 "$HOME/Repos/harmony/hub1-flash-backup-2026-12-07"; do
    [ -n "$candidate" ] || continue
    if [ -f "$candidate/mtd4.bin" ]; then FLASH_DIR=$candidate; break; fi
done
if [ -z "$FLASH_DIR" ]; then
    echo "SKIP: Hub 1 flash dump not present; the virtual hub was not booted"
    exit 0
fi
if ! command -v qemu-system-mips >/dev/null 2>&1; then
    echo "SKIP: qemu-system-mips not found; the virtual hub was not booted"
    exit 0
fi
if [ ! -f "$HERE/out/vmlinux-hubvm" ]; then
    echo "SKIP: hub-vm kernel not built (sh tools/hub-vm/build-kernel.sh); the virtual hub was not booted"
    exit 0
fi

exec sh "$HERE/check.sh" --skip-install
