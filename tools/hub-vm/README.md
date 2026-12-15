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
# once: build the pinned kernel (default: 2.6.31 Path A; pass --kernel 618 for Path B;
# needs Docker; embeds the stock BusyBox, so it needs the extracted rootfs locally —
# $STOCK_ROOTFS_DIR, re/rootfs-pristine or ../re/rootfs-pristine)
sh tools/hub-vm/build-kernel.sh             # builds out/vmlinux-hubvm-2631 (Path A)
sh tools/hub-vm/build-kernel.sh --kernel 618 # builds out/vmlinux-hubvm (Path B)

# boot (copies Hub 1's flash dump; originals are never written)
sh tools/hub-vm/run.sh --reset            # 2.6.31, phram mode, 64 MB guest RAM
sh tools/hub-vm/run.sh --mode ide         # persistent flash image
sh tools/hub-vm/run.sh --ram 32           # 32-tight profile (mem=23M, installer capacity calibration, #453)
sh tools/hub-vm/run.sh --ram 32-real      # 32-real runtime profile (mem=33M, MemTotal ~29,676 kB vs real 30,036 kB)
sh tools/hub-vm/run.sh --kernel 618       # boot Path B's 6.18.65 kernel instead
sh tools/hub-vm/run.sh --stop

# full checks: boot -> rc3 install -> desktop Update -> reboot
sh tools/hub-vm/check.sh                  # defaults to --kernel 2631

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

1. **Kernel** — two selectable kernels (`--kernel 2631|618`, or `HUBVM_KERNEL`,
   default `2631`):
   - **Path A (default, `--kernel 2631`)**: Logitech's own Linux 2.6.31 tree
     (`Harmony.hub.4.3.48.mips-linux-2.6.31.tar.zip`, sha256-pinned in
     `build/build_usb_eth_asix.sh`), configured with
     `third_party/linux-2.6.31-harmony/harmony-hub-4.15.600.config` +
     `hubvm-2631.config` (`CONFIG_LOCALVERSION="-hubvm"` so AR7240 `.ko`
     modules do not load on Malta) and built in `Dockerfile.2631` (pinned
     Ubuntu 24.04 amd64) with the pinned Bootlin 2017.05 `mips32-uclibc`
     GCC 5.4.0 toolchain. Three patches (`patches-2631/`):
     `0001-reproducible-compile-and-initramfs.patch` (deterministic
     `SOURCE_DATE_EPOCH`/`KBUILD_BUILD_*` timestamps),
     `0002-mtd-phram-block2mtd-cmdlinepart.patch` (4th `erasesize` arg for
     `phram`, 3rd `label` arg + `cmdlinepart` + `async_synchronize_full()`
     for `block2mtd`), and `0003-malta-irq-cpu-base.patch` (restore
     `MIPS_CPU_IRQ_BASE` and set Malta PCI `io_map_base`). Reproducible
     bit-for-bit across clean builds (`out/vmlinux-hubvm-2631`).
   - **Path B (`--kernel 618`)**: Linux 6.18.65 (kernel.org tarball,
     sha256-pinned in `build-kernel.sh`), `malta_defconfig` + `hubvm.config`,
     built with Ubuntu 24.04 `mips-linux-gnu` GCC 13.3.0 in Docker (or
     natively). `CONFIG_PAGE_SIZE_4KB=y` is essential: the stock uClibc
     0.9.30.1 loader cannot map libraries under the malta defconfig's 16 KB
     pages. One patch is applied (`patches/0001-squashfs-legacy-lzma.patch`,
     adapted from the same project's Path B kernel patch): mainline squashfs
     has no LZMA decompressor, and Hub 1's root partition uses the 2009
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
   `/mnt/data`, JFFS2 cache at `/mnt/cache`; inspects `/proc/filesystems`
   at runtime: on 2.6.31 (`unionfs`, no `devtmpfs`), it mounts `unionfs`
   (`dirs=/mnt/data=rw:/mnt/root=ro`) directly and keeps the squashfs
   `/dev/*` nodes; on 6.18 (`overlay`, `devtmpfs`), it rename-migrates
   the flat data partition into `upper/` + `work/` subdirectories and
   mounts overlayfs. It then moves `/mnt/cache`, `/proc`, and `/sys`
   onto the new root and `exec`s the hub's own `/sbin/init`. From there
   everything is stock: BusyBox init runs `rcS`, which sources the
   Melodious `rcS.local` from `/data` and starts `/data/codex/init.sh`,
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
- Guest RAM budgets: `--ram 64` gives the kernel 64 MB. `--ram 32-real`
  gives `mem=33M` (`MemTotal` ~29,676 kB, within 2% of real 32 MB hubs'
  30,036 kB with the real resident set running) for runtime testing.
  `--ram 32` / `--ram 32-tight` maps to `mem=23M` (see Calibration below):
  the settled installer-measured usable RAM then matches a real 32 MB hub
  for installer capacity checks, though MemTotal reads ~19,556 kB.
  `/var/volatile` staging therefore fills the same way a real 32 MB
  hub's does — which is also why rc2's staging can stall here (below).

Faked or different, exactly:

- **Kernel**: on Path A (`--kernel 2631`, default), Logitech's own Linux
  2.6.31 kernel compiled for Malta instead of AR7240/Hornet — same
  JFFS2, unionfs, squashfs-lzma, `ramfs` `/var/volatile` (`CONFIG_TMPFS`
  off, no `Shmem:` in `/proc/meminfo`), and VM footprint (`MemTotal`
  61,196 kB at `--ram 64` / 28,708 kB at `--ram 32` vs Hub 1's 62,524 kB
  and 32 MB hubs' 30,036 kB). On Path B (`--kernel 618`), generic 6.18.65
  Malta (modern scheduler, reclaim, JFFS2, `overlayfs` with `upper/` +
  `work/`). Timing in both is QEMU's, not the hub's.
- **Flash chip**: phram (RAM) or block2mtd (IDE disk), not SPI NOR.
  No bad blocks, no write-disturb, no erase latency worth speaking of;
  JFFS2 sees the same 64 KiB erase blocks and partition sizes (guest
  `/proc/mtd`: data/cache 5120 KiB at 64 KiB erase, matching the dump),
  which is what the #452 accounting depends on — verified by the
  rc2-enospc replay below hitting ENOSPC at #452's fill level.
- **Root layering**: 2.6.31 uses the stock `unionfs` directly on `/mnt/data`;
  6.18 uses `overlayfs` (rename-migrating `/mnt/data` into `upper/` + `work/`).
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
| rc2 install at #452 fill → ENOSPC | `cp: write error: No space left`, rolled back (writes failed with ~106 KiB still reported free) | **Reproduced** at the #452 condition (not dump fill, where rc2 legitimately fits): `/data` filled to 108 KiB free, rc2 preflight `verdict=ALLOWED`, then ENOSPC writing `codexactivity.lua.codex-new`, rc=1, SSH + Dropbear links intact after. Rollback of two files also failed ENOSPC beside the filler (real #452 rollback completed; the filler is not removable user data, so this VM result is stricter there, not more generous) |
| rc2 tight-flash wiring → Dropbear links (#436) | `ln -sf` unlink then ENOSPC (desktop, pre-fix build) | **Not reproduced** on the rc2 Python path: links intact after the ENOSPC rollback (the #436 wiring fix is in the rc2 tag; the missing-in-rc2 fix is #452's tier fallback, which rc3 has) |
| rc2 at 32 MB → #453 RAM verdict | `BLOCKED_ROLLBACK_CAPACITY` (`ram_free_bytes=5513216` < required `6744708`) | **Not reproduced — known more generous than real at rc2's measurement point** (see Calibration): at `--ram 32` (`mem=23M`, settled usable 4424 kB vs real 5384 kB) rc2's post-staging measurement reads ~6900 kB (staging OOM-kills residents, freeing anon the sum then credits) → `ALLOWED`, or the final 1.8 MB staging upload times out at 197 s under memory pressure. Do not trust a green rc2-at-32 MB result from this VM |
| rc3 (zip) at 32 MB, Python path | installs via desktop app on the #453 hub (rc3 release) | **Blocked — rc3-zip installer bug caught at faithful RAM levels**: `BLOCKED_ROLLBACK_CAPACITY`, usable 4284416 B, `/cache` free "unknown" (the `CACHE_OTA_PROBE` exit-code bug). The desktop Update path at 32 MB installs fine (`check.sh` desktop stage PASS), as on the real hub |
| main installer at 32 MB (`check.sh`) | n/a (post-rc3) | Python stage sees the rc3 zip's installer (above); usable RAM measured 5505024 B — within 0.2% of #453's real 5513216 B. Desktop stage PASS, reboot PASS |

## Calibration: RAM and flash vs real hubs

RAM figures (installer-measured usable = MemFree + Inactive(file) +
SReclaimable, the `ram_status` sum in `install_webui.py`): real 32 MB
hubs measure **5384 kB** (#453, `ram_free_bytes=5513216`, required
6744708 B → refused) and **9000 kB** by meminfo (#502: MemFree 4672 +
Inactive(file) 3576 + SReclaimable 752 at MemTotal 30036 kB). A settled
(engine-warm) VM at `mem=32M` measures ~13000 kB (MemTotal 28708 kB,
AnonPages ~6000 vs real ~9500 kB, Inactive(file) ~11000 vs real
3576 kB — idle pages become credited file cache), while `--ram 32-real`
(`mem=33M`) gives `MemTotal` ~29,676 kB (-1.2% of real 30,036 kB) for
runtime 32 MB tests; `--ram 32` / `--ram 32-tight` maps to `mem=23M`:
MemTotal then reads ~19500 kB and the settled sum ~4400 kB; `check.sh`
at 32 MB measured 5505024 B, matching #453.
Cache shaping cannot move the sum (drop_caches turns Inactive(file)
into MemFree; tmpfs filler pages land in Inactive(file) themselves —
both measured), and ballast-holder variants starve TCG reclaim. The
residual gap is rc2-specific: it measures *after* staging ~4.5 MB to
tmpfs, and in the VM that allocation OOM-kills residents (engine
included), freeing ~2.4 MB of anon that the sum then credits
(4424 kB settled → ~6900 kB measured → ALLOWED), or stalls the last
upload (197 s timeout at `mem=23M`). **Known more generous than real
for rc2-at-32 MB: do not gate an rc2-class verdict on this VM.**

Flash: the VM's MTD geometry matches the dump (64 KiB erase blocks,
5120 KiB data/cache — guest `/proc/mtd`), the jffs2 config is the
stock kernel's, and at #452's fill (~106 KiB free, reproduced with
incompressible filler) rc2 hits ENOSPC mid-install exactly as on the
real hub. At dump fill (1272 KiB free) rc2 legitimately installs —
that is the installer's sequential/prune arithmetic agreeing with
jffs2, not VM generosity.


## Saves and the remote matrix

`remote_matrix.py` records each change-sync save's every attempt: HTTP
status, seconds to answer, `Retry-After` and the text, the hub's uptime
and writer heartbeat when it was pressed, and the engine's own log lines
around it. A 503 with `Retry-After` is pressed again after that many
seconds, for up to 240 s, as a person would. `--tag` and `--slot-base` let
two runs of the same states share a host.

`test_save_32mb.py --until STEP` stops after one step (for example
`map-save-806k`); `HUBVM_READY_WAIT_S` lengthens the boot wait on a host
running other virtual hubs.

Timing on this VM depends on host load. With other virtual hubs running
(load average above the core count), reloads take two to three times
longer and SSH probes time out; such a cell is not evidence either way.

## Boots, soak, the reload wedge and the reload limit at 32 MB (`test_boot_soak_32mb.py`)

**One virtual hub at a time.** Give the tool its own `--name`, `--ssh-port`
and `--web-port` when another virtual hub may be running: it clears its
work folder (`work/<name>`) before every boot, so never keep anything of
your own in a folder with that name. Exits 0 with SKIP when QEMU, the
2.6.31 kernel or the SSH key is missing, like the other hub-vm tools.

`boots` boots a pre-installed image N times on one profile and records OOM
kills, residents that did not come up, MemFree and installer-usable RAM at
settle, the engine pid and the watchdog file age. `soak` runs 32-real for N
minutes of mixed use (saves, Home Assistant state pushes, activity starts, a
backup and restore, two screen-remote sync replays) with 30 s host samples
and a guest 1 s loop that logs every second the engine's watchdog file is
over 8 s old, together with how late the loop itself woke and any clock
step, so an engine stall is told apart from the whole guest pausing.
`wedge` grows the config past 806 kB, restores it and its devices, then
tries a save every minute. `reloads` grows the config past 806 kB, backs it
up, then performs six full reloads after restoring it (alternating the full
bundle and devices-only restores) and reports the watchdog file's worst age
over each reload window; it fails if any window goes over 10 s. With
`--wait-uptime N` it then holds the same boot only until guest uptime N
seconds (for example 990 s, just past the stock crashlog cleanup pass at
about 15 min after engine start) before capturing the guest logread and
worst watchdog age, instead of running a long idle soak.

The soak also writes the worst watchdog-file age it saw to
`/var/volatile/s4-wdmon-max` and prints it as `WORST_WD`.

`reload` is the proof for the reload limit (codexactivity.lua
`engineReload`): one large restore (`--scenario restore`: grow, backup,
restore, restore devices) or one large save (`--scenario save`) at 32-real,
then `/api/config-ready` every 5 s and a save every 30 s until the hub has
finished or has given its final answer, and for `--after-s` longer. The JSON
result's `outcome` is `finished` (ready again and a save saved),
`final` (the hub said the engine is not coming back and the hub must be
restarted: `final_after_s` is when, counted from the restore or save) or
`limit` (still "try again" when `--limit-s` ran out, which is a failure).
`ready` lists every change of `/api/config-ready`, `engine_log` what the
engine and the plugin logged, `engine_threads` and `engmon` what the engine
process was doing at the end, and `--log` takes the hub's whole log (saved
as soon as the outcome is known: a wedged hal task logs a line a second and
pushes the reload out of the hub's log ring). `--probe-release` is a
diagnostic on a hub that gave the final answer: it records what the hal
daemon's connection looks like, then stops that daemon to see whether the
engine is released (the result's `probe` says: `engine_lines_after_hal_killed`,
`ready_after_hal_killed`, `save_after_hal_killed`). It is never a fix.

    python3 tools/hub-vm/test_boot_soak_32mb.py reload --base-image flash.bin \
        --scenario restore --name reload1 --ssh-port 12392 --web-port 18392 \
        --json reload1.json --log reload1.log

What it showed on a 32-real hub with a Hue gateway whose bridge cannot be
reached: the engine's reload sometimes never returns. Inside the reload the
engine's main task asks Logitech's hal task for `rf.info`
(`getAutomationConfiguration`); the Hue plugin, waiting for its bridge,
asks the same task for `wifi.status` every 30 s from several of its tasks,
and when one of those requests arrives while the hal task still has the
engine's, the engine's request is never answered. From then on the hal task
logs "HAL connection retry" once a second and answers nothing to anyone;
the engine process stays alive and idle, and its main task is parked until
the hub restarts.

The VM has no `/dev/watchdog`: the stock watchdog logs "can't open watchdog
device" at boot and exits, so nothing here reboots a stalled engine, and
nothing restarts a dead one either. Read file ages against the real hub's
15 s limit.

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
