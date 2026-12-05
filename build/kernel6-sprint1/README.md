# Kernel6 Sprint1 — stock userland on 6.x (Hub 2 only)

Worktree/branch: `feat/kernel6-sprint1`. Builds Harmony-NG **v4.0.0** kernel
(Linux 6.18.65, commit `4dbb65cd`, `feat/kernel6-remote` lineage) with the
**smallest possible changes** to keep Logitech stock rootfs (`/sbin/init`,
`hal`, luaworks) runnable. Never write `mtd0` (u-boot) or `mtd6` (mfg/ART).
Only `mtd1` may be rewritten; `mtd2` stays the fallback.

## Files
- `harmony_hub.sprint1.config` — copy of Harmony-NG `harmony_hub.config`
  (`build/kernel6/`) + 1 additive change (below).
- `ar9330_logitech_harmony-hub.sprint1.dts` — copy of Harmony-NG DTS with
  stock-exact partitions (below).
- `build.sh` — Linux build recipe (Linux host with
  `mips-linux-gnu-gcc flex bison bc xz mkimage`), sha-pinned tarball
  `6.18.65 / c92606f9…`, slot-fit check 1.875 MB.
- `validate.py <cand.uImage> <stock-mtd1.bin>` — offline Gate 2 header check.

## Config diff vs Harmony-NG v4 (reason per change)
| Change | Reason |
|---|---|
| `+CONFIG_USB_CONFIGFS_SERIAL=y / USB_F_SERIAL=m / USB_U_SERIAL=m` | Console over micro-USB: no soldering, no serial adapter, UART is BT-owned. Gate 3 first-boot observability. Verify slot fit (still ≤1.875 MB). |
| No other config change | Prefer exact vendor config. `KEXEC`/`NETCONSOLE` deferred (size + not needed for first boot). |

## Device-tree diff vs Harmony-NG v4 (reason per change)
| Change | Reason |
|---|---|
| Split `data 10 MB @0x5f0000 + state 64 KB @0xfe0000` → `data 5 MB @0x5f0000 + cache 5 MB @0xaf0000` | Gate 2: MTD map must match stock `/proc/mtd` **exactly** (offsets+sizes). Merged layout + state marker would misplace later writes and reformat risk. Stock JFFS2 `data`/`cache` kept as-is. |
| `u-boot` + `mfg` stay `read-only` (ART calibration read-only) | Hard rule: never write bootloader or ART. |

## Gate 2 offline validation (Mac, no kernel built yet)
Run against `~/Repos/harmony/hub2-flash-backup-2026-12-05/`:
- Header of stock mtd1: `magic 0x27051956, load 0x80002000, entry 0x801cb980,
  comp LZMA(3), size 0xE82AB`, hcrc/dcrc pass (see `validate.py`).
  Candidate must use `mkimage -A mips -O linux -T kernel -C lzma -a 0x80060000
  -e <kernel_entry>` with LZMA `dict=8MiB` + size patch (Harmony-NG method);
  arch/OS/type/comp must match what U-Boot accepts.
- Partition map: sprint1.dts matches stock 16 MB table exactly for all 7 nodes.
- Filesystems: `unsquashfs -s` on `mtd3.bin` → squashfs 4:0 **LZMA** (stock
  crypto-API variant, unextractable on Mac). 6.x cannot mount it (**SQUASHFS_XZ**
  only in config) → root must be **repacked as XZ** before first boot; repack
  not done in Sprint 1. `data`/`cache` are JFFS2 big-endian (matches
  `CONFIG_JFFS2_FS=y + XATTR`); must mount without reformat.
- Boot path: stock `bootargs=console=none init=/sbin/init`; DTS
  `console=ttyATH0,115200`. Sprint1 uses initramfs `/init` (overlayfs) then
  execs `/sbin/init` — stock initramfs `init.c` must still honour
  `init=/sbin/init`; not yet wired.
- **Full uImage build still TODO** (needs Linux toolchain; not present on Mac).

## Licence / credit
- Reused (GPL-2.0): Harmony-NG DTS, `harmony_hub.config`, 4 kernel patches,
  drivers `harmony_pimento.c`, `harmony_cc2544.c`, `harmony_i2s.c` (need
  replay/pimento patches separately). Linux 6.18.65 GPL-2.0.
- Credit: Harmony-NG (`iranl/harmony-ng`, MIT repo overall) in README and any
  kernel source release; GPL driver headers retained.
- NOT reused: `hub_btstack` (non-commercial, out of scope), Harmony-NG
  userland/`hal` replacement, firmware blobs.

## Next fixes (after Sprint 1)
- IR hold/repeat: port `replay_start` + IRQ re-arm into `harmony_i2s.c`.
- `/dev/rffw` missing (CC2544 firmware flash for pairings/factory reset).
- BLE: our own BlueZ (BTstack not usable). Wi-Fi `wlanconfig`/VAP → `nl80211`.
