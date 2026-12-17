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
KERNEL_SEL="${HUBVM_KERNEL:-2631}"
case "$KERNEL_SEL" in
    2631) KERNEL_BIN="$HERE/out/vmlinux-hubvm-2631" ;;
    618) KERNEL_BIN="$HERE/out/vmlinux-hubvm" ;;
    *) echo "FAIL: HUBVM_KERNEL must be 2631 or 618" >&2; exit 2 ;;
esac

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
if [ ! -f "$KERNEL_BIN" ]; then
    echo "SKIP: hub-vm kernel not built (sh tools/hub-vm/build-kernel.sh --kernel $KERNEL_SEL); the virtual hub was not booted"
    exit 0
fi

exec sh "$HERE/check.sh" --kernel "$KERNEL_SEL" --skip-install
