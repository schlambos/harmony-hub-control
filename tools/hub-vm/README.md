# hub-vm — the stock hub firmware, booted whole under QEMU

**SIMULATED HUB — no live device.** The guest net is QEMU user-mode
networking bound to `127.0.0.1` only; nothing is bridged to the LAN and
nothing can reach Logitech. The flash image carries Hub 1's identity, so
it must never be given a LAN-reachable address.

`tools/hub-emu` and `tools/engine-boot-test` run the hub's programs one at
a time under `qemu-mips` (user mode) on the host filesystem. hub-vm boots
the **whole stock system**: a generic big-endian MIPS kernel for QEMU's
Malta board, Hub 1's real flash partitions (copies) as MTD devices at
their real sizes, the hub's own BusyBox as PID 1's shell and init, its
init scripts, engine, Dropbear and web UI. Installs, updates and reboots
therefore hit the same BusyBox applets, the same JFFS2 fill levels and the
same RAM budgets as a real hub — the conditions behind #452, #453 and the
rc1 breadcrumb escape.

## Quickstart

```sh
# once: build the pinned kernel (needs Docker or gcc-mips-linux-gnu 13.3.0;
# embeds the stock BusyBox, so it needs the extracted rootfs locally —
# $STOCK_ROOTFS_DIR, re/rootfs-pristine or ../re/rootfs-pristine)
sh tools/hub-vm/build-kernel.sh

# boot (copies Hub 1's flash dump; originals are never written)
sh tools/hub-vm/run.sh --reset            # phram mode, 64 MB guest RAM
sh tools/hub-vm/run.sh --mode ide         # persistent flash image
sh tools/hub-vm/run.sh --ram 32           # a 32 MB hub (#453)
sh tools/hub-vm/run.sh --stop

# full checks: boot -> rc3 install -> desktop Update -> reboot
sh tools/hub-vm/check.sh

# replay the known escapes against rc1/rc2 (evidence table)
sh tools/hub-vm/replay.sh
```

Ports (host side, all `127.0.0.1`): web UI `18080` (`HUBVM_WEB_PORT`),
SSH `12222` (`HUBVM_SSH_PORT`). `check.sh` defaults the web forward to
`8080` because `install_webui.py` probes the hub's port 8080 on the host
it is given.

Missing flash dump or QEMU: `run.sh`/`check.sh`/`replay.sh` print `SKIP`
and exit 0, like `tools/engine-boot-test`. CI has no firmware and skips.
The built kernel and work images live in `out/` and `work/` (gitignored):
the kernel embeds stock firmware binaries and the flash image is Hub 1's
dump — neither is ever committed.

## How it boots

1. **Kernel** — Linux 6.18.65 (kernel.org tarball, sha256-pinned in
   `build-kernel.sh`), `malta_defconfig` + `hubvm.config`, built with the
   pinned Ubuntu 24.04 `mips-linux-gnu` GCC 13.3.0 in Docker (or natively
   with the same compiler). Malta is big-endian MIPS32r2 (24Kc), the same
   userland ABI as the hub. `CONFIG_PAGE_SIZE_4KB=y` is essential: the
   stock uClibc 0.9.30.1 loader cannot map libraries under the malta
   defconfig's 16 KB pages. One patch is applied to the pinned tree
   (`patches/0001-squashfs-legacy-lzma.patch`, adapted from the same
   project's Path B kernel patch): mainline squashfs has no LZMA
   decompressor, and Hub 1's root partition uses the 2009
   mksquashfs-lzma layout (compression id 2).
2. **Flash** — copies of `mtd0..mtd6` concatenated into one 16 MiB image,
   split by the stock `mtdparts` names (u-boot 64k, kernel 960k,
   kernel2 960k, **root/squashfs 4096k ro, data/JFFS2 5120k, cache/JFFS2
   5120k**, mfg 64k) at the real sizes, so `/data` and `/cache` start at
   Hub 1's real fill level. Two backing modes:
   - `phram` (default): QEMU `-device loader` puts the image in guest RAM
     at 128M and `phram` makes it an MTD device. The kernel is told the
     real RAM with `mem=` (`mem=64M@0` / `mem=32M@0`) while QEMU runs
     `-m 256` to hold the phram hole. Writes live in guest RAM.
   - `ide`: hybrid — the RO squashfs root from phram (squashfs on a
     block2mtd-backed mtdblock hangs in blk-mq; reproduced here, and
     noted in Path B's malta config), data/cache/mfg from an IDE disk
     image via `block2mtd`, each device exposing only its slices
     (`mtdparts` `;`-separated specs in one parameter). Writes to
     data/cache persist in the work image across guest reboots and QEMU
     restarts — the mode `check.sh` defaults to, for the reboot stage.
3. **Root** — the initramfs (embedded in the kernel) contains the hub's
   own BusyBox + uClibc libs and `tools/hub-vm/pivot.c`, a small static
   helper compiled into `/init` (the stock kernel's linuxrc is inside
   its initrd, not in the extracted rootfs, and the hub's BusyBox has
   no chroot/switch_root/pivot_root applets, so the helper does the
   boot loader's job): mounts squashfs at `/mnt/root`, JFFS2 data at
   `/mnt/data`, JFFS2 cache at `/mnt/cache`; migrates the flat data
   partition into `upper/` + `work/` subdirectories (overlayfs needs
   upperdir/workdir as separate subtrees — a rename-only, one-time-per
   -copy step); overlays them on the new root (stock used unionfs;
   overlayfs is the mainline equivalent), binds the stock mount points,
   then `exec`s the hub's own `/sbin/init`. From there everything is
   stock: BusyBox init runs `rcS`, which sources the Melodious
   `rcS.local` from the data upper and starts `/data/codex/init.sh`,
   the engine (`luaworks`), Dropbear and `codex_webui` on 8080.
4. **Network** — QEMU user mode only (`pcnet`, the Malta NIC):
   `hostfwd` for SSH (guest 22) and the web UI (guest 8080) to
   `127.0.0.1` ports. Before stock init, the early init brings `eth0`
   up with the stock BusyBox `udhcpc` (QEMU DHCP: 10.0.2.15). The guest
   keeps Hub 1's files (cloud blocker on in its `/data/codex` config);
   no route to Logitech exists from user-mode networking to the guest's
   configured names in any case.

## What's real, what's faked

Real (the hub's own binaries and data, byte for byte):

- Hub 1's flash copies: squashfs root, JFFS2 data (upper) and cache at
  real sizes and real fill; every Melodious file, hub identity, keys
  and resources from the dump.
- Stock BusyBox 1.13.4 (PID 1, `/bin/sh`, `rcS`, install scripts) — the
  applet set that made rc1's breadcrumb fail (`wc` does not exist).
- Stock `luaworks` engine + Melodious Lua, stock Dropbear links
  (`/usr/sbin/dropbear` wrapper and `/data/codex/bin/dropbear*`,
  `/data/rootssh/bin/*`), `codex_webui` on 8080, JFFS2 itself (same
  partition sizes, same fill, kernel JFFS2 in the guest).
- Guest RAM budgets: `--ram 32` gives the kernel 32 MB, like the hubs
  in #453. `/var/volatile` staging therefore fills the same way.

Faked or different, exactly:

- **Kernel**: generic 6.18.65 Malta, not the stock 2.6.31 Atheros
  kernel. Syscall/ABI surface is the stable MIPS32 o32 one; kernel
  internals (scheduler, reclaim, JFFS2 code vintage) are modern. Timing
  is QEMU's, not the hub's.
- **Flash chip**: phram (RAM) or block2mtd (IDE disk), not SPI NOR.
  No bad blocks, no write-disturb, no erase latency worth speaking of;
  JFFS2 sees the same 64 KiB erase blocks and partition sizes, which is
  what the #452 accounting depends on.
- **Unionfs → overlayfs** for the merged root (upper = data JFFS2,
  lower = root squashfs). Overlayfs needs upperdir/workdir as separate
  subtrees, so on first boot per flash copy the flat data partition is
  rename-migrated into `upper/` (+ empty sibling `work/`) at the JFFS2
  root; those two names then sit beside the upper layer, invisible in
  the merged root, costing a few directory entries of flash.
- **Kernel modules**: the stock `.ko` files (built for 2.6.31/AR9330)
  cannot load. `rcS`/`rcS.local` try and fail, listed here once:
  `athrs_gmac`, `ath_i2s`, `cc2544`, `kernel/drivers/usb/gadget/ath_udc`,
  `kernel/drivers/usb/gadget/gadgetfs` (etc/modules);
  `asf`, `adf`, `ath_hal`, `ath_rate_atheros`, `ath_dev`, `umac`
  (etc/modules.wlan); `art` (etc/modules.tde, TDE mode only). Boot
  continues without them, as it does on a hub when a module fails.
- **Hardware services**: no RF (`/dev/rfspi`, CC2544), no IR (I2S
  capture), no Bluetooth controller (`hci0` never appears, so stock
  `hciattach`/`bluetoothd` never start), no ath0 Wi-Fi (the guest NIC
  is `eth0`; `wpa_supplicant -iath0`, `wlanconfig`, `netmonitor` fail
  and are skipped by their scripts), no gadget USB (`usbhid` finds no
  UDC), no watchdog device, no TDE input class, no hardware version in
  `mfg` beyond what the dump carries. `hal` is tried for real first; it
  cannot drive hardware that is not there. With `--stub-hal`, the
  `tools/hub-emu` hal seam is bind-mounted in its place instead:
  `/usr/bin/hal` becomes a sleeper stub, and `hcitool` /
  `codex_hal_ltcp` become the hub-emu stubs (adapted to the stock
  BusyBox applets). The engine boots without hal (as in
  engine-boot-test), but every hal call — wifi.status, rf.info, IR,
  LED — fails or times out. Nothing pretends otherwise.
- **Identity/network**: guest IP is QEMU's 10.0.2.15 with QEMU's MAC;
  the hub ID, SSH keys and wifi config inside the flash are Hub 1's,
  which is safe only because user-mode networking keeps the guest off
  the LAN.

Never testable here (hardware-only, Hub 1 stays the gate): radios and
RF remotes, IR send/learn, Bluetooth pairing, screen-remote sync and
touch sync, USB gadget/wizard enumeration, LED behaviour, power-on
timing, and anything Logitech's cloud would have answered.

## Low-flash installs (`lowflash.sh`)

`lowflash.sh` boots a fresh hub, fills `/data` with incompressible filler
until the hub reports `--free-kb` free, runs an install, and judges the hub
afterwards: `COMPLETED` (every payload file new), `REFUSED` (exit 2, every
file still its old md5) or `ROLLED-BACK` (install started, ran out of flash,
every file back at its old md5) — any of them only with no temp files left,
SSH and the web UI up, and the Dropbear links intact. A hub with some old
and some new files is a FAIL.

```sh
sh tools/hub-vm/lowflash.sh --free-kb 184                    # python install
sh tools/hub-vm/lowflash.sh --free-kb 106 --skip-flash-check # force the rollback path
sh tools/hub-vm/lowflash.sh --free-kb 184 --via desktop --zip <hub zip>
```

The rc4 gate (`hub1-rc4-install/hubvm/WRITES.md`) found, at 184 KB free,
that the released rc4 installer started (737,280 B probe), ran out of flash
at its last file, and rolled back into a mixed-version hub with the web UI
gone: the preflight credited the flash of replaced files a running process
still had open, and five rollback restores then had no room beside the new
copies. With the fixes, `lowflash.sh` at 184 KB and at 106 KB reports
`REFUSED` (preflight, exit 2, old md5s, web UI up), and with
`--skip-flash-check` at 184 KB `ROLLED-BACK` (exact old md5s, web UI up);
the released rc4 installer at 184 KB reports FAIL (3 new files, 14 old,
web UI down) — the regression this guards.

## Replay evidence

`replay.sh` re-runs the escapes this VM exists to catch, against the
published rc1/rc2/rc3 hub zips at Hub 1's dump fill level (1,268 KiB
free on `/data` — the same tightness as the Hub 1 incidents):

| Escape | Real hub | VM |
|---|---|---|
| rc1 breadcrumb never trims (no `wc`) | grew to 494 KiB | **Reproduced**: 60,200 B stayed 60,200 B under rc1 `flush`; rc3 trimmed the same file to 32,766 B |
| rc2 install at Hub 1 fill → #452 ENOSPC | `cp: write error: No space left`, rolled back | **Reproduced**: `could not write /data/codex/bin/codex_webui.codex-new: cp: write error: No space left on device`, rc=1, rollback verified, hub unchanged, SSH + Dropbear links intact |
| rc2 tight-flash wiring → Dropbear links (#436) | `ln -sf` unlink then ENOSPC (desktop, pre-fix build) | **Not reproduced** on the rc2 Python path: links intact after the ENOSPC rollback (the #436 wiring fix is in the rc2 tag; the missing-in-rc2 fix is #452's tier fallback, which rc3 has) |
| rc2 at 32 MB → #453 RAM verdict | `BLOCKED_ROLLBACK_CAPACITY` (req. 6,744,708 B) | **Reproduced**: `ram_required_bytes=6717471 > ram_free_bytes=2842624` → `BLOCKED_ROLLBACK_CAPACITY` |
| rc3 at 32 MB | installs via `/cache` staging (#460) | **Blocked — installer bug caught by the VM**: `CACHE_OTA_PROBE` (install_webui.py + desktop hub-update.js) is a shell loop whose exit code is its last `[ -e ]` test, so it exits 1 whenever `/cache/factoryreset` is absent and `/cache` staging never enables. Verified on host shell and in the guest; appending `; true` to the probe lets rc3 install at 32 MB in the VM (`verdict=ALLOWED`, staged on `/cache`). Hub 1 (64 MB) never exercises this path. |

## Cost per run

Kernel build is a one-off (cached tarball + compiler image; an
incremental rebuild after a pivot/stub change is ~2 minutes, a full
rebuild ~10). Boot to the web UI measured ~5 s (phram and ide) on
Apple Silicon — QEMU TCG Malta is much faster than the hub's CPU here,
which is a fidelity caveat for timing-sensitive behaviour, not for the
capacity/RAM outcomes above. A full `check.sh` (boot + two installs +
reboot) is a few minutes; `replay.sh` boots four times with three
installs. As a release check next to Hub 1 it would add minutes, not
hours — but the rc3@32M finding shows it should gate the installers'
capacity paths, which Hub 1's 64 MB simply cannot reach.
