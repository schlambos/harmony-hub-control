#!/usr/bin/env python3
"""[CI] The payload size budget: the tightest supported hub must still update.

Every release made the payload bigger, and every few releases a hub that
updated fine before could not (#83, #411, #452, #453, #466, #502). This
check runs the installers' own capacity planner (install_webui.py
capacity_placement for RAM and /cache, sequential_flash_plan for /data;
the PowerShell installer and the desktop updater are line-for-line copies,
proved by InstallerParityContract) on the current payload, upgrading the
oldest supported release (BASELINE below, 2.5.0's file sizes) on the
tightest supported hub (TIGHTEST below):

  * a 32 MB hub: usable RAM as @clemon79's #453 hub measured it, and the
    /cache free space Hub 1 has;
  * /data at #452's level: Hub 1's flash filled to 106 KB reported free,
    which is TIGHTEST_DATA_FREE once the installers' automatic cleanup of
    old backup generations has run (measured on the hub VM).

It fails when that hub can no longer take the update, and says which
files grew since the baseline, largest growth first, and by how much the
budget is over. When it passes it prints the headroom: how much more the
payload's flash use can grow before it fails.

    python3 tools/ci/check_payload_budget.py            # check
    python3 tools/ci/check_payload_budget.py --report   # also list every file

Raising TIGHTEST_DATA_FREE (dropping support for fuller hubs) is a product
decision: say so in the PR and in docs/INSTALL.md's requirements table.

On `next` (3.0) that model is the wrong one: 3.0 needs Linux 6.18 and Layout R
(D22), whose /data is `mtd4`, 5,696 KiB, with a 1,536 KiB floor. While Layout
R's device tree is in the tree the check models that instead: the files a 3.0
image installs (the D27 builder's own payload loader, so no 2.6.31 USB modules,
the pinned Dropbear, and no bundled plugin packages), each at the installer's
flash_estimate, on an empty mtd4. It fails when the payload passes
LAYOUT_R_PAYLOAD_CAP or leaves less than the floor.

That is a payload-growth gate. It knows nothing about what a user keeps, so it
does not prove that a real hub's migrated data fits: the QEMU `mtd4-migrated`
gate measures that on images built from backups. `--stock-2x` runs the 2.x
model anyway (it fails on `next`, by the amounts it prints).
"""
from __future__ import annotations

import argparse
import importlib.util
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]

# 2.5.0 raw sizes per destination (git ls-tree -l v2.5.0 payload/...): the
# oldest release the 2.6 installers update from. Files 2.5.0 did not have
# are first created by the update. busybox-extra, the USB modules and the
# other files 2.5.0 already shipped byte-identical are listed too: they
# cost nothing when unchanged, and the planner skips them by md5, not size.
BASELINE_VERSION = "2.5.0"
BASELINE = {
    "/data/codex/bin/busybox-extra": 418688,
    "/data/codex/bin/codex_androidtv": 233496,
    "/data/codex/bin/codex_bt_pair_agent": 83160,
    "/data/codex/bin/codex_bthid_keyboard": 89544,
    "/data/codex/bin/codex_dhcpd": 31464,
    "/data/codex/bin/codex_hal_ltcp": 53848,
    "/data/codex/bin/codex_hbus": 47160,
    "/data/codex/bin/codex_portal": 48680,
    "/data/codex/bin/codex_usbeth": 57752,
    "/data/codex/bin/codex_webos": 216232,
    "/data/codex/bin/codex_webui": 1464184,
    "/data/codex/modules/usb-net/README.md": 9876,
    "/data/codex/modules/usb-net/asix.ko": 28352,
    "/data/codex/modules/usb-net/ax88179_178a.ko": 30200,
    "/data/codex/modules/usb-net/cdc_ether.ko": 11916,
    "/data/codex/modules/usb-net/cdc_ncm.ko": 19216,
    "/data/codex/modules/usb-net/r8152.ko": 45664,
    "/data/codex/modules/usb-net/usbnet.ko": 33388,
    "/data/codex/androidtv-input-presets.json": 1817,
    "/pkg/codexactivity/codexactivity.lua": 186372,
    "/pkg/codexmqtt/codexmqtt.lua": 24802,
    "/data/codex/androidtv_service.sh": 976,
    "/usr/sbin/dropbear": 52,
    "/usr/sbin/dropbearkey": 48,
    "/data/codex/init.sh": 4778,
    "/opt/luaworks/tasks/connectserver/netservicestarter.lua": 73291,
    "/data/codex/offline_egress_guard.sh": 13193,
    "/etc/init.d/rcS.local": 8379,
    "/data/codex/recovery_ap.sh": 1980,
    "/data/codex/usb_eth_service.sh": 49933,
    "/data/codex/webos_service.sh": 947,
}
# Files 2.5.0 shipped that an update leaves alone (same bytes in 2.6).
UNCHANGED_SINCE_BASELINE = {
    "/data/codex/bin/busybox-extra", "/data/codex/bin/codex_dhcpd", "/data/codex/bin/codex_portal",
    "/data/codex/bin/codex_usbeth", "/usr/sbin/dropbearkey", "/data/codex/androidtv-input-presets.json",
}

# What runs on a hub while it updates: the files a process has open (the
# held-open scan on the 2.6.31 hub VM booted from Hub 1's flash). Their old
# copy's flash only comes back once the process stops.
HELD_OPEN = {
    "/data/codex/bin/codex_androidtv", "/data/codex/bin/codex_bthid_keyboard",
    "/data/codex/bin/codex_webos", "/data/codex/bin/codex_webui", "/data/codex/bin/dropbearmulti",
    "/data/codex/androidtv_service.sh", "/data/codex/offline_egress_guard.sh",
    "/data/codex/recovery_ap.sh", "/data/codex/webos_service.sh",
}

# The tightest supported hub (see the module docstring).
TIGHTEST_RAM_USABLE = 5_513_216      # #453: ram_free_bytes on a 32 MB hub
TIGHTEST_CACHE_FREE = 4_440_064      # Hub 1's /cache (hub1-rc4-install WRITES.md)
# Free /data after the installers' automatic cleanup, as the planner sees
# it, on the tightest matrix cell (tools/hub-vm/matrix.sh --state
# ram32,data106: Hub 1's flash filled to 106 KB reported free, #452's level).
# Measured there: flash_free_after_cleanup_bytes=671744. A hub that full with
# no old backups to clean up is refused plainly before anything is written.
TIGHTEST_DATA_FREE = 671_744


LAYOUT_R_DTS = ROOT / "build/kernel6-sprint1/ar9330_logitech_harmony-hub.layout-r.dts"
LAYOUT_R_BUILDER = ROOT / "build/kernel6-sprint1/tools/build_migrated_mtd4.py"
# The most the 3.0 payload may take on mtd4 (flash_estimate bytes): 2,190,496
# when recorded on 2026-12-21, rounded up to the next 64 KiB eraseblock. A
# regression cap, not a target; raise it in the PR that needs it, saying why.
LAYOUT_R_PAYLOAD_CAP = 2_228_224


def load_installer():
    sys.path.insert(0, str(ROOT))
    spec = importlib.util.spec_from_file_location("install_webui_budget", ROOT / "install_webui.py")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def load_builder():
    spec = importlib.util.spec_from_file_location("build_migrated_mtd4_budget", LAYOUT_R_BUILDER)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def layout_r_inventory(builder, root: Path = ROOT) -> dict[str, bytes]:
    """Every file a 3.0 image installs, by destination. Raises the builder's
    MigratedMtd4Error on a bundled plugin package or stamp."""
    files, dropbear, _version = builder._load_payload(
        root, root / "payload/bin/dropbearmulti", builder.DEFAULT_DROPBEAR_PIN)
    inventory = {f"/{dest}": data for dest, _mode, data in files}
    inventory["/data/codex/bin/dropbearmulti"] = dropbear
    for dest in inventory:
        if dest.endswith(".mpk") or builder.BUNDLED_STAMP_RE.match(dest.lstrip("/")):
            raise builder.MigratedMtd4Error(f"refusing bundled plugin file in the payload inventory: {dest}")
    return inventory


def check_layout_r(mod, builder, root: Path = ROOT, report: bool = False) -> int:
    try:
        inventory = layout_r_inventory(builder, root)
    except builder.MigratedMtd4Error as error:
        print(f"payload-budget: FAILED (Layout R): {error}")
        return 1
    flash = {dest: mod.flash_estimate(data, dest.rsplit("/", 1)[-1]) for dest, data in inventory.items()}
    largest = sorted(flash, key=flash.get, reverse=True)
    if report:
        for dest in largest:
            print(f"  {dest}: {len(inventory[dest])} bytes ({flash[dest]} on flash)")
    total = sum(flash.values())
    # df's free space on an empty mtd4: JFFS2 holds back its GC eraseblocks.
    empty = builder.LAYOUT_R_MTD4_BYTES - builder.GC_RESERVE_BLOCKS * builder.ERASEBLOCK_SIZE
    free = empty - total
    keep = free - builder.DEFAULT_FLOOR_KIB * 1024
    print(f"payload-budget: Layout R, {len(inventory)} files: {sum(map(len, inventory.values()))} bytes raw, "
          f"{total} bytes estimated on JFFS2 (cap {LAYOUT_R_PAYLOAD_CAP}). On an empty "
          f"{builder.LAYOUT_R_MTD4_KIB:,} KiB mtd4 that leaves {free // 1024:,} KiB free; kept user data may take "
          f"at most {keep // 1024:,} KiB of flash before the {builder.DEFAULT_FLOOR_KIB:,} KiB floor.")
    print("payload-budget: this gates payload growth only. It is not proof that a real hub's migrated data fits: "
          "the QEMU `mtd4-migrated` gate measures that on backup-derived images.")
    problems = []
    if total > LAYOUT_R_PAYLOAD_CAP:
        problems.append(f"the payload is {total - LAYOUT_R_PAYLOAD_CAP} bytes over its regression cap of "
                        f"{LAYOUT_R_PAYLOAD_CAP}")
    if keep < 0:
        problems.append(f"the payload alone leaves mtd4 {-keep} bytes under its floor")
    if problems:
        print(f"payload-budget: FAILED: {'; '.join(problems)}. Largest on flash: "
              + ", ".join(f"{dest.rsplit('/', 1)[-1]} {flash[dest]}" for dest in largest[:5]))
        return 1
    print(f"payload-budget: OK. {LAYOUT_R_PAYLOAD_CAP - total} bytes of growth left under the cap.")
    return 0


def plan(mod, scale: float = 1.0):
    """(changed rows, sequential fits/required, placement) for the current
    payload over the baseline; scale multiplies every new file's flash
    (to find the headroom)."""
    inst = mod.Installer.__new__(mod.Installer)
    inst.args = mod.parse_args(["--hub-host", "budget"])
    inst.hub_id = "1"
    inst.build_inventory()
    rows = []
    for cand in inst.candidates:
        if cand.kind not in ("binary", "runtime", "plugin") or cand.dest == mod.DROPBEAR_DEST:
            continue
        if cand.dest in UNCHANGED_SINCE_BASELINE and BASELINE.get(cand.dest) == cand.bytes:
            continue
        old = BASELINE.get(cand.dest, 0)
        new_flash = int(cand.flash_bytes * scale)
        old_flash = new_flash * old // max(cand.bytes, 1)
        rows.append((cand.dest, cand.bytes, old, new_flash, old_flash))
    steps = [(nf, of, d in HELD_OPEN, old > 0, mod.held_binary(d)) for d, _b, old, nf, of in rows]
    fits, _tier2, required = mod.sequential_flash_plan(steps, TIGHTEST_DATA_FREE)
    costs = [(b, old, nf + of) for _d, b, old, nf, of in rows]
    batches, refused = mod.capacity_placement(costs, TIGHTEST_RAM_USABLE, TIGHTEST_CACHE_FREE)
    return rows, fits, required, batches, refused


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--report", action="store_true", help="list every changed file")
    ap.add_argument("--stock-2x", action="store_true",
                    help="run the 2.x stock-/data model even though this tree is Layout R")
    args = ap.parse_args(argv)
    if LAYOUT_R_DTS.is_file() and not args.stock_2x:
        return check_layout_r(load_installer(), load_builder(), report=args.report)
    mod = load_installer()
    rows, fits, required, batches, refused = plan(mod)
    grew = sorted(((b - old, d, old, b) for d, b, old, _nf, _of in rows if b > old), reverse=True)
    if args.report:
        for d, b, old, nf, of in rows:
            print(f"  {d}: {old} -> {b} bytes ({nf} on flash, old copy {of})")
    ok = fits and refused is None
    print(
        f"payload-budget: upgrading {BASELINE_VERSION} on the tightest supported hub "
        f"({TIGHTEST_RAM_USABLE // 1024} kB usable RAM, {TIGHTEST_CACHE_FREE // 1024} KB /cache, "
        f"{TIGHTEST_DATA_FREE // 1024} KB /data after cleanup): needs {required // 1024} KB of /data, "
        f"staged in {len(batches)} batch(es) on {','.join(sorted({w for _i, w in batches})) or '-'}"
    )
    if not ok:
        print("payload-budget: FAILED: that hub can no longer take this update.")
        if not fits:
            print(f"  /data: needs {required} bytes, the budget is {TIGHTEST_DATA_FREE} "
                  f"(over by {required - TIGHTEST_DATA_FREE}).")
        if refused is not None:
            print(f"  RAM and /cache: {rows[refused][0]} fits neither, even alone.")
        print(f"  Files that grew since {BASELINE_VERSION}, largest first:")
        for delta, d, old, b in grew[:8]:
            print(f"    {d}: +{delta} bytes ({old} -> {b})")
        print("  Shrink them. Raising TIGHTEST_DATA_FREE here instead drops support for hubs with less "
              "free flash: a product decision the PR and docs/INSTALL.md's requirements must state.")
        return 1
    # Headroom: how much more flash the payload may use before this fails.
    lo, hi = 1.0, 3.0
    for _ in range(30):
        mid = (lo + hi) / 2
        _r, f2, _req, _b, ref2 = plan(mod, mid)
        if f2 and ref2 is None:
            lo = mid
        else:
            hi = mid
    total_flash = sum(nf for _d, _b, _o, nf, _of in rows)
    print(f"payload-budget: OK. Headroom: the changed files ({total_flash // 1024} KB on flash) may grow "
          f"about {(lo - 1) * 100:.1f}% (~{int(total_flash * (lo - 1)) // 1024} KB on flash) before "
          f"this hub can't update. Largest growth since {BASELINE_VERSION}: "
          + ", ".join(f"{d.rsplit('/', 1)[-1]} +{delta // 1024} KB" for delta, d, _o, _b in grew[:3]))
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
