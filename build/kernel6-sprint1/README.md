# Linux 6.18 for Hub 2 with stock userland

## 3.0 Layout R: one complete BusyBox and the partition line

Layout R (`ar9330_logitech_harmony-hub.layout-r.dts`) now makes `mtd3` a
3,136 KiB slim root (49 x 64 KiB erase blocks) and `mtd4` a 5,696 KiB data
partition (89 EBs); `mtd1` (960 KiB), `mtd2` (1,728 KiB), `mtd5` (4,736 KiB)
and `mtd6` (64 KiB) are unchanged. mtd3 grew by 3 EBs for the complete
BusyBox 1.37 build (135 applets), which replaces the stock BusyBox 1.13.4
(332,108 B) and the retired `busybox-extra`. 135 unused `FEATURE_*` options
were trimmed (unicode, xz/lzma/bzip2 archive autodetect, the TLS/wget-https
stack, volumeid probes except the swap signature,
vi/less/top/editing extras), and two `syslogd` options that break the system
log are off ([BUSYBOX.md](../../docs/BUSYBOX.md)): 924,520 -> 777,512 B with
the same applet list.
The slim root image measures **3,117,056 B (3,044 KiB)** with the new binary
(vs 2,953,216 B with the stock binary in the same tree): +163,840 B, so 48
EBs fit and the 49th is the required margin. `tools/build-slim-root.sh`
fails closed above 3,211,264 B and proves the new binary, every applet link
and the absence of `busybox-extra`.

Hub 1's `mtd4` budget is **measured**, not projected: the QEMU `layout-r`
gate extracts Hub 1's real flash backup onto Layout R's `mtd4`, applies this
PR's payload and reports `df` at the payload and explicit on-demand plugin waves
(JFFS2 compressed sizes). Releases carry no MPKs. The figures below are historical
measurements with the former bundled wave, not current release behavior.
On the 5,696 KiB partition, Hub 1's data with that payload left
**1,320 KiB free with no plugins** (1,328 KiB once the bundled webOS and
Android TV plugins are installed and the legacy daemons they replace are
retired) — **below the 1,536 KiB floor by 216 KiB**
(the old `5,568 - 3,426 = 2,142 KiB` arithmetic ignored what 3.0 itself adds
to `mtd4`: the larger `codex_webui`, `codex_ble`, `plugin-service`, the
bundled webOS/Android TV plugins, and Hub 1's real logs/backups the
projection cleaned away). Two TV plugins (Samsung + Fire TV) leave 1,116 KiB
(-420 KiB) and three (with Roku) 1,052 KiB (-484 KiB). The floor is not met
on Hub 1 with this partition line; the open options are a further BusyBox
trim, taking the mtd3 headroom from `mtd5` instead, or a smaller mtd3 step
backed by a smaller margin — an owner decision, so the gate fails closed
until one is made. The dongle pack (932 KiB) also does not fit on `data`
under the floor, so it stays a USB/`mtd5` set unless `/rescue` is dropped.
The QEMU `budget` gate measures both partitions.

## One-slot 6.18 `kexec` loader (`mtd1`) and 3.0 recovery hardening

Instead of flashing a ~1.80 MB two-slot image across `mtd1` + `mtd2` (which
destroys Logitech's stock 2.6.31 fallback in `mtd2`), `build.sh loader` builds
a minimal one-slot 6.18 `kexec` trampoline (`out/harmony-hub-loader.uImage`,
strictly enforced `<= 983,040` B; measured `662,395` B with `320,645` B spare)
that flashes into **`mtd1` alone**, leaving **`mtd2` completely untouched** so
U-Boot's `bootm 0x9f010000 ; bootm 0x9f100000` automatic fallback to stock
2.6.31 remains intact.

- **Trampoline boot path (`initramfs/loader-init.c`, `loader.config`,
  `patches/0009-mips-kexec-synci-cache-flush.patch`):** mounts `mtd5` read-only
  directly (no `CONFIG_BLOCK`), reads `/kernel6/boot/active` (with automatic
  fallback to `/kernel6/boot/previous` when present and valid), authenticates
  `SHA256SUMS` against its directory ID and `kernel.uImage` by SHA-256, checks
  U-Boot header/data CRCs, decompresses the LZMA payload with a bounded decoder
  (`initramfs/unlzma.h`), passes U-Boot's original command line (`mem=`,
  `factoryreset`, etc.) through a 4 KiB MIPS32r2 purgatory, flushes D/I-caches
  with `synci` + `jr.hb` for AR9330 24Kc coherency, and calls `kexec_load` +
  `reboot(LINUX_REBOOT_CMD_KEXEC)` into the full stage-2 6.18 kernel. If `mtd5`
  has no valid stage-2 kernel, PID 1 never panics: it logs the error, lights
  the solid red front LED via `/dev/gpiochip0` (GPIO 1 active-low), and halts
  cleanly.
- **Stage-2 & `mtd5` (`5 MiB` JFFS2) space policy (measured in QEMU):**
  - Clean `mtd5` provides `4,816 KiB` usable JFFS2 space (`4,804 KiB` on Hub 2's
    stock `mtd5.bin`).
  - Core module set (`k6s2-modules.tar`, 69 modules + wolfSSL `wpa_supplicant`):
    `2,616 KiB` JFFS2 (`2,920 KiB` used, `2,200 KiB` avail).
  - Core set + full stage-2 (`harmony-hub-k6s2.uImage`, `1,804 KB`, with
    embedded `/rescue` Wi-Fi modules): `4,732 KiB` used, **`388 KiB` avail**
    (fits cleanly; stage via `tools/stage-stage2.sh` under `k6-stage`). A
    no-`/rescue` stage-2 (`1,261 KB`) leaves `940 KiB` avail.
  - Only **one** Hub stage-2 kernel fits on `mtd5` alongside the core module
    set (two copies hit `ENOSPC`); `mtd2` keeps the golden stock 2.6.31
    hardware fallback, while `/kernel6/boot/previous` is supported whenever two
    stage-2 bundles fit.
  - The optional dongle set (`k6s2-dongle-modules.tar`, `1,528 KiB` JFFS2) does
    not fit simultaneously on `mtd5` alongside stage-2 + core set (shortfall
    `~588 KiB` even without `/rescue`, `~1,140 KiB` with full stage-2). When
    using the one-slot loader, stage optional dongles on USB storage or `mtd4`
    (or prune stage-2 / compress sets in a future sprint).
- **`mtdflash.c` header-last write (`build.sh mtdflash`):** erases block
  `0x00000` first (invalidating any prior U-Boot magic to `0xFFFFFFFF`), erases,
  writes, and verifies blocks `0x10000..0xe0000`, re-verifies all tail blocks,
  and writes + verifies block `0x00000` (U-Boot magic/CRC header) **last**. A
  power cut anywhere before the final block leaves `mtd1` with invalid magic so
  U-Boot falls straight through to stock `mtd2`.
- **PID 1 no-panic `recovery_root()` (`initramfs/init.c`):** fatal `require()` /
  `exit(1)` calls inside `recovery_root()` are replaced with soft error logging
  and graceful degradation (keeping serial console and red LED fault indication
  alive instead of looping in a 5 s kernel panic), and `require()` itself halts
  safely when called as PID 1.
- **Symmetric return-to-stock & Unionfs whiteouts (`initramfs/restore-stock-data.h`,
  `initramfs/data-migration.h`):**
  - `migrate_data()` translates stock 2.6.31 Unionfs `.wh.<name>` files to
    overlayfs `0:0` char whiteouts and `.wh.__dir_opaque` files to
    `trusted.overlay.opaque="y"` (power-cut idempotent), so deleted stock files
    stay hidden under 6.18.
  - `restore-stock-data` recursively merges `upper/` back into flat `mtd4`
    (checking top-level and nested collisions before mutating anything),
    translates overlayfs `0:0` char whiteouts back to `.wh.<name>` and
    `trusted.overlay.opaque="y"` back to `.wh.__dir_opaque`, and strips all
    `trusted.overlay.*` xattrs so stock 2.6.31 sees a clean Unionfs `mtd4`.
- **Empty-cache recovery contract (`qemu_test.sh store`, `recovery`):**
  Sprint 2 removed the ~531 KB embedded rescue `wpa_supplicant` from the kernel
  image (re-embedding it pushes `harmony-hub-k6s2.uImage` to `1,998,468` B, over
  the `1,966,080` B two-slot limit, and leaves only `192 KiB` free on `mtd5`).
  - When at least one staged set exists on `mtd5` (`recovery`, `store damage`,
    `store mismatch`), `/init` loads `/rescue/*.ko`, borrows `wpa_supplicant`
    from `mtd5`, and brings up recovery Wi-Fi + DHCP + key-only Dropbear SSH.
  - When `mtd5` has **no staged set at all** (`store missing`, e.g. right after
    `factoryreset` or an erased `mtd5`), `/init` loads `/rescue/*.ko`, logs
    `recovery: no WPA2 supplicant available (mtd5 has no staged set)`, and enters
    an explicitly **serial-only** recovery root (`ttyGS0` login on Hub, `ttyS1`
    on Malta) with zero PID 1 panic.
- **QEMU & host proofs:** `./docker.sh qemu/qemu_test.sh oneslot` proves
  `mtdflash` header-last ordering, Malta trampoline -> SHA-256 -> `kexec` ->
  stage-2 (`rw` + night mode across reboot with `mtd2` byte-identical to stock),
  missing/corrupt stage-2 safe fault halt without PID 1 panic, and `active` ->
  `previous` fallback. Host unit suites `mtdflash` and `k6-unlzma` run in
  `tools/ci/run_suites.sh`.

## Sprint 2: review fixes, USB host/Ethernet/storage, 5 GHz and BLE dongles (k6s2)

One image (`harmony-hub-k6s2.uImage`, TAG `k6s2`) with:

- **A1 memory:** the DTS no longer hard-codes `mem=64M`;
  `CONFIG_MIPS_CMDLINE_DTB_EXTEND` appends U-Boot's command line, so its `mem=`
  sizes RAM on 32 MB and 64 MB hubs alike. `stage-module-set.sh` refuses to stage
  6.18 on a 32 MB hub until its RAM fit is measured.
- **A2 USB port:** normal boot starts as gadget and loads gadgetfs, so stock
  `usbhid` owns the port as `046d:c129` and the Setup Wizard's USB steps work.
  The serial gadget (`g_serial`) stays in the verified core set but `/init`
  skips it on a normal boot; recovery loads it and its getty asks for a login
  (no passwordless root shell). Host mode is owned by
  `payload/scripts/usb_port_service.sh` (see below).
- **A3 `/dev/rffw`:** `harmony_cc2544` also registers the stock firmware node.
  It implements the TI debug-port protocol from the stock module (chip-id
  gated; page erase/program with verify; `erase` = chip erase; read dumps
  flash 0x0000-0x6fff), transcribed from `re/ghidra/c/cc2544_ko.c`.
- **A4 staging on stock:** `stage-module-set.sh` works on a stock 2.6.31 hub:
  no `/proc/self/ns/mnt` there, so `k6-stage` proves its private namespace
  with `K6_STAGE_NS=1`, and an already-mounted stock `/cache` no longer
  aborts staging.
- **A5 factory reset:** with U-Boot's `factoryreset` flag now reaching `/init`
  (Pair held at power-on), it erases **`mtd4` (`data`) only** and boots straight
  back into a fresh 6.18 install. Sprint 2 erased `mtd4` *and* `mtd5` the stock
  way; that was safe on the two-slot image, where the kernel lived in `mtd1` and
  `mtd2`. Since #409 the stage-2 6.18 kernel, the module sets and the boot
  pointers live on `mtd5`, so a Pair-hold factory reset on a one-slot hub erased
  the running kernel: the loader found no stage-2 and called `fault_halt()` (red
  LED), `mtd1` was still valid so U-Boot never fell back to `mtd2`, and the hub
  needed serial to recover. QEMU: `qemu/qemu_test.sh factoryreset` (the reset,
  then an ordinary reboot into 6.18 on a fresh data partition; it fails on the
  Sprint 2 behaviour).
- **A6 `/cache` in RAM:** `/init` mounts a tmpfs at `/cache` in the running
  system, so crash logs and OTA staging never write `mtd4`. USB storage, when
  present, is an additional sink offered by the storage service.
- **A8.1 pstore:** `CONFIG_PSTORE_RAM` with console capture on the DTS ramoops
  reservation; `/init` mounts it at `/sys/fs/pstore`.
- **A8.4 idle CPU:** `CONFIG_NO_HZ_IDLE` (Hub 2 measured 285 timer IRQ/s and
  133 RCU softirq/s at idle on k6s1e).
- **A8.5 jitterentropy:** dropped from the module set (built only because
  `CRYPTO_DRBG` selects it; it fails to load here and nothing needs it).

**Dongle set.** USB Ethernet (`r8152`, `asix`, `ax88179_178a`, `cdc_ether`,
`cdc_ncm`), USB storage (`sd_mod`, `usb_storage`, VFAT + ext4), the MT7610U/
MT7612U 5 GHz driver (`mt76x0u`/`mt76x2u`) and `btusb` (Realtek only) are a
second, optional set: `out/k6s2-dongle-modules.tar`. It carries the
owner-approved firmware (`mediatek/mt7610u.bin`, `regulatory.db`,
`rtl_bt/rtl8761bu_fw.bin`, `rtl_bt/rtl8761bu_config.bin`; pinned commits and
SHA-256 in `build.sh`). The hub boots, associates and reaches recovery with
the dongle set missing, late, removed or corrupt; core networking never
depends on it. Modules shared with the core set (mac80211, usbcore) stay in
the core set.

**Where the dongle set lives (one-slot hubs).** PR `#409` proved `mtd5`
holds stage-2 + the core module set but not core + stage-2 + the dongle set
together, so the dongle set can be staged in three places and
`usb_port_service.sh` searches them in this order:

1. `/data/kernel6/dongle/<id>` — `mtd4`. `stage-dongle-set.sh --target data`
   refuses to breach the 1,536 KiB `mtd4` floor.
2. `/mnt/usb-storage/kernel6/dongle/<id>` — a USB stick on the powered OTG
   hub. Verified by SHA-256 with regular-file / no-symlink checks, then
   **copied to `/var/volatile/k6-dongle/<id>` and re-verified** so the bytes
   `insmod` gets are the bytes that verified.
3. `/mnt/k6-dongle/kernel6/dongle/<id>` — `mtd5`, for two-slot hubs and for
   one-slot hubs whose `mtd5` still has room.

The ID is the SHA-256 of the set's `SHA256SUMS` and is compiled into the
image exactly like `MODULE_SET_ID`: `/init` writes it to
`/ram/codex-dongle-id`, and both `stage-dongle-set.sh` (`--expect`, defaulting
to that file) and `usb_port_service.sh` refuse any set that does not hash to
it. A set that only agrees with itself, or one from another build, is never
loaded. Every consumed file — `load.list`, `dongle.dep`, each module and each
firmware blob — is checked against the manifest immediately before it is
used, and absolute paths, `..` and symlinks are rejected. On stock 2.6.31
none of this runs.

*Measured on the `k6s2` build* (JFFS2/zlib estimate = per-file `gzip -9`):
the whole set is 3,117,760 B raw / **1,251 KiB**; the closure needed to mount
`/mnt/usb-storage` (`scsi_common`, `scsi_mod`, `usb-storage`, `sd_mod`,
`fat`, `vfat`) is 478,832 B raw / **189 KiB**. `nls_base`, `nls_cp437`,
`nls_iso8859-1` and `crc16` are already in the core set. Moving that 189 KiB
into the core set would leave `mtd5` only about 199 KiB free on a full hub —
less than a replacement core set needs beside the running one — and would
make core boot depend on optional-dongle modules, so the storage drivers
**stay in the dongle set**. `--target usb` is therefore a second location for
a hub that can already load them, not a cold-boot one; on a one-slot hub the
supported place is `--target data`. On Hub 2 that is expected to be refused
(2,460 KiB free, 1,251 KiB needed, 1,536 KiB floor): the gate working, not a
bug. Host tests: `tests/dongle_storage_test.sh`.

## Read-only SquashFS-xz packs on `mtd5` (core and dongle)

`REVIEW_FLASH_STORAGE_LAYOUT.md` §3C / Option 1: the read-only sets are stored as
**SquashFS-xz images with 128K blocks** instead of extracted JFFS2 directories.
`build.sh` (`package_pack`) builds `out/k6s2-core.sqfs` and `out/k6s2-dongle.sqfs`
from the very same set directories the `.tar` archives come from
(`mksquashfs -b 128K -comp xz -noappend -all-root -no-xattrs -no-exports
-mkfs-time <SOURCE_DATE_EPOCH> -processors 1`, so the bytes are reproducible), and
records each pack's ID: **the SHA-256 of the pack file itself**
(`out/k6s2-core-pack-id`, `out/k6s2-dongle-pack-id`). Those IDs are compiled into
`/init` (`CORE_PACK_ID`, `DONGLE_PACK_ID`) exactly like `MODULE_SET_ID`, and
`/init` writes them to `/ram/codex-core-pack-id` and `/ram/codex-dongle-pack-id`.

- **`/init` (`initramfs/module-store.h`).** It mounts `mtd5` read-only, hashes
  `/kernel6/packs/<CORE_PACK_ID>/core.sqfs` and compares it with the compiled-in
  ID **before** anything else: only then does it attach the file to a free loop
  device (`/dev/loop-control`, `LOOP_CTL_GET_FREE`, `LOOP_SET_FD`) and mount it
  `ro,nodev,nosuid,noexec` as `squashfs` at `/mnt/k6-pack`. Inside the mount the
  existing rules still apply: the manifest must hash to `MODULE_SET_ID`, every
  file it names must match before the first `finit_module`, and the supplicant is
  copied to RAM. Afterwards the pack is unmounted, the loop device released and
  `mtd5` unmounted, so no store mount is left for stock userspace. A pack that is
  missing, late, corrupt or from another build is never mounted and never loaded:
  `/init` falls back to an extracted set when one verifies, and otherwise to the
  embedded recovery set, exactly as before. The same verified pack is what
  recovery borrows its `wpa_supplicant` from (only when the pack's SHA-256 is this
  build's ID).
- **Dongle pack (`payload/scripts/usb_port_service.sh`).** The pack is searched
  first, in the **`data`, then `usb`, then `cache`** order from #432
  (`/data/kernel6/packs/<id>/dongle.sqfs`,
  `/mnt/usb-storage/kernel6/packs/<id>/dongle.sqfs`,
  `/mnt/k6-dongle/kernel6/packs/<id>/dongle.sqfs`). A USB pack is copied to
  `/var/volatile/k6-dongle-pack/<id>` and **re-verified** before it is mounted, so
  the bytes that mount are the bytes that verified. The slim root's BusyBox
  `losetup` applet attaches it (`losetup -f`, then `losetup DEV FILE`), and it is
  mounted `ro,nodev,nosuid,noexec`; cleanup releases it with `losetup -d`. `dongle_cleanup` unmounts the pack, releases
  the loop device and drops any `mtd5` mount. With no pack the extracted dongle
  set is still used, so nothing regresses on a hub staged before packs existed.
- **Staging.** `tools/stage-pack.sh [--target cache|data|usb] [--expect ID]
  [--name core|dongle] FILE.sqfs` runs under `k6-stage`. It hashes the whole file
  and compares it with the expected ID before writing a byte, copies to a
  temporary name, hashes the copy, and publishes it by `mv` (so a cut leaves the
  old pack or nothing), then hashes the published file again. It refuses
  symlinks, a non-regular file, a wrong ID, and a target that would break the
  `mtd4` (`1,536 KiB`) or `mtd5` (`448 KiB`, D18) floor.
- **Kernel.** `sprint2.config` adds `CONFIG_SQUASHFS_XZ=y`, `CONFIG_XZ_DEC=y` and
  `CONFIG_BLK_DEV_LOOP=y` to stage-2 (`sprint1b-size.config` and `sprint1e.config`
  no longer turn the first two off). The review also lists
  `CONFIG_MTD_BLOCK_RO=y`: in 6.18 it is mutually exclusive with
  `CONFIG_MTD_BLOCK=y` (`drivers/mtd/Kconfig`: `depends on MTD_BLOCK!=y`), and
  this image mounts `mtd5` through `mtdblock`, so it cannot be enabled; the packs
  are loop-mounted read-only and need no MTD block device of their own. The
  one-slot loader reads stage-2 from JFFS2 and needs none of this, so
  `harmony-hub-loader.uImage` is unchanged.
- **QEMU.** `qemu/qemu_test.sh pack` (good pack; corrupt, missing and wrong-ID
  packs refused, never mounted, boot continues in embedded recovery) and
  `qemu/qemu_test.sh budget` (measured `mtd5` and `mtd4` usage). Host:
  `tests/dongle_storage_test.sh` covers the pack staging and loading rules.

**Measured (`qemu_test.sh budget`, clean store, this build's artifacts).**

| what | bytes / KiB |
| --- | --- |
| `k6s2-core.sqfs` | `1,662,976 B` (`1,624.0 KiB`) |
| `k6s2-dongle.sqfs` | `954,368 B` (`932.0 KiB`) |
| `harmony-hub-k6s2-layout-r.uImage` (stage-2 norescue, as staged on `mtd5`) | `1,275,422 B` (`1,246 KiB`) |
| `harmony-hub-loader.uImage` | `662,395 B` (the loader needs none of this) |
| `mtd5` clean | `4,480 KiB` free |
| `mtd5` after stage-2 | `3,200 KiB` free |
| `mtd5` after `core.sqfs` | `1,544 KiB` free |
| `mtd5` with `dongle.sqfs` as well | `588 KiB` free — fits under the **448 KiB floor (D18)**, so every dongle family fits on the store |
| Hub 1 `mtd4` as flashed (2026-12-07) | `3,848 KiB` used, `1,272 KiB` free on the stock 5,120 KiB data partition |
| Hub 1 Layout R `mtd4` (5,696 KiB), this payload, no plugins | **~1,320 KiB free (measured 1,316–1,328 KiB across runs, `layout-r` gate)** — **below the 1,536 KiB floor** (pre-existing since PR #519, which fails the gate closed on it) |
| Hub 1 Layout R `mtd4` + 2 TV plugins (Samsung + Fire TV) | **1,116 KiB free (measured, PR #519)** — **420 KiB below the floor** |
| Hub 1 Layout R `mtd4` + 3 TV plugins (+ Roku) | **1,052 KiB free (measured, PR #519)** — **484 KiB below the floor** |
| Hub 1 `mtd4` with the dongle pack (`--target data`, 932 KiB) | `~1,320 - 932 = ~388 KiB` free — the `1,536 KiB` floor still refuses it (the pack belongs on `mtd5`, where D18 makes it fit) |

Measured again for the 448 KiB reserve (2026-12-12, `layout-r` gate Proof 6):
clean `mtd5` leaves `4,480 KiB`; stage-2 (norescue) + `core.sqfs` leave
`1,424 KiB`; adding `dongle.sqfs` leaves **`468 KiB` free**, above the
**448 KiB** reserve (D18: 7 erase blocks; JFFS2 garbage collection needs
about 5). Under the old 512 KiB reserve the same pack was refused about
20 KiB short. The `mtd4` 1,536 KiB floor is unchanged, and Hub 1 `mtd4`
remains below it (payload-only wave measured ~1,320 KiB free this run) —
that shortfall predates this change and the gate fails closed on it.

Measured again for the `regulatory.db` fix (2026-12-18, same Proof 6): the
stage-2 initramfs carries the pinned `regulatory.db` (`6,348 B`, the pinned
file; the review's 4,896 B was never its size) at `/lib/firmware`, which
grows the Layout R stage-2 `harmony-hub-k6s2-layout-r.uImage` from
`1,389,275 B` to `1,391,484 B` (`+2,209 B`) and the two-slot
`harmony-hub-k6s2.uImage` from `1,930,351 B` to `1,933,443 B` (`+3,092 B`);
the initramfs is uncompressed in the kernel and the uImage is LZMA. Clean
`mtd5` leaves `4,480 KiB`; stage-2 + `core.sqfs` leave `1,420 KiB`; adding
`dongle.sqfs` leaves **`468 KiB` free**, still above the 448 KiB reserve
(D18). Hub 1 `mtd4` measured `1,124 KiB` free payload-only and `584 KiB` with
the bundled plugins; the gate still fails closed on that pre-existing floor
only.

Measured again for the size review (2026-12-19, same Proof 6): the unused
kernel modules are gone. `tcp_bic`/`tcp_htcp`/`tcp_westwood` are unset in
`sprint2.config` and `recovery.config` (they build `default m` under
`TCP_CONG_ADVANCED`; nothing selects them and Reno stays the default), and
`usb_f_obex` is excluded from the shipped sets in `build.sh`:
`USB_G_SERIAL` selects it for the recovery serial console, but `g_serial`
looks its functions up by name and defaults to CDC ACM (`use_obex` off), and
no symbol dependency pulls it in. `selftests.ko` stays in the dongle set:
`NET_SELFTESTS` is `def_tristate` from `PHYLIB`, and `asix` calls
`net_selftest_*` unguarded, so dropping it would break the dongle Ethernet
driver's load. The core set drops from 73 to 69 modules (`k6s2-modules.tar`
-30,720 B raw; `k6s2-core.sqfs` 1,667,072 to 1,662,976 B); the dongle set is
unchanged. The loader and recovery printk rings drop from shift 17 to 15
(`vmlinux` -307,200 B in each; `harmony-hub-loader.uImage` 672,226 to
671,576 B, `harmony-hub-recovery.uImage` 1,620,346 to 1,618,186 B): QEMU boot
logs to kexec, to the fault halt and to `recovery root ready` are 24-54
lines (at most 2.9 KiB captured), so a 32 KiB ring still holds the whole
boot log. The slim root stays at 256K squashfs blocks: rebuilt at 128K it
measures 3,215,360 B, larger than the 256K image (3,117,056 B) and 4,096 B
over the `mtd3` limit. Clean `mtd5` leaves 4,480 KiB; stage-2 + `core.sqfs`
leave 1,428 KiB; adding `dongle.sqfs` leaves **472 KiB free**, still above
the 448 KiB reserve (D18). Hub 1 `mtd4` measured 1,316 KiB free with the
payload alone and 492 KiB with the bundled plugins; the gate still fails
closed on that pre-existing floor only.

Measured again for the Harmony-NG kernel6 port (2026-12-19, `build.sh`
outputs): LZMA1 `lc=1,lp=2,pb=2` (props `0x6d`) and the config trims shrink
the two-slot `harmony-hub-k6s2.uImage` from `1,932,092 B` to `1,905,251 B`
(`-26,841 B`), the Layout R stage-2 from `1,391,120 B` to `1,373,438 B`
(`-17,682 B`), `harmony-hub-loader.uImage` from `671,576 B` to `662,395 B`
(`-9,181 B`) and `harmony-hub-recovery.uImage` from `1,618,186 B` to
`1,598,080 B` (`-20,106 B`), with the AR9330 ath9k patches and the Hub
driver fixes included. `k6s2-core.sqfs` is unchanged at `1,662,976 B`.

Measured again with IPv6 off (2026-12-21, same Proof 6, against the commit
before it): the two-slot `harmony-hub-k6s2.uImage` drops from `1,905,609 B` to
`1,806,773 B` (`-98,836 B`) and the Layout R stage-2 from `1,374,492 B` to
`1,275,422 B` (`-99,070 B`); the loader and recovery images are unchanged. With
`dongle.sqfs` staged, `mtd5` keeps **588 KiB free** (488 KiB before). Hub 1
`mtd4` measured 1,220 KiB free payload-only (1,212 KiB before); the gate still
fails closed on that pre-existing floor only.

Payload and idle RAM (2026-12-21, same payload). `tools/ci/check_payload_budget.py`
models the payload alone: 30 files, `3,861,815 B` raw, `2,190,496 B` estimated on
JFFS2 (cap `2,228,224 B`), which leaves 3,300 KiB of an empty `mtd4` free and at
most 1,764 KiB for kept user data above the floor. `qemu_test.sh mtd4-migrated`
measured 2,288 KiB free on the migrated Hub 1 image (2,548 KiB with its TVs
converted) and 3,132 KiB on the Hub 2 stock one. `qemu_test.sh idle-rss`
(`mem=64M`, six boots, no plugin installed) measured `5,232 kB` of idle VmRSS over
the 13 processes every 3.0 hub runs, each at its highest; the regression caps add
up to `5,760 kB` and are not a product RAM budget.

## Updating the store when the new pack does not fit beside the old one

The review's "live atomic updates intact" holds only for the extracted sets: a
replacement `core.sqfs` is ~1.6 MB and `mtd5` has under 1 MB free once stage-2,
`core.sqfs` and `dongle.sqfs` are on it, so **the new pack cannot be staged next
to the old one**. The update path is therefore explicit, and it is Option A:
**verify off-flash, then replace in place, boot pointer last.**

1. **Verify in RAM (or on `mtd4`).** Upload the new stage-2 bundle and the new
   pack to a RAM-backed directory (`/ram`, a 12 MiB tmpfs; `mtd4` when RAM is
   short). `stage-pack.sh --expect <new pack ID>` and `stage-stage2.sh` hash the
   whole file before they write anything, and the new pack ID is the one the new
   stage-2 image carries — never the running image's `/ram/codex-core-pack-id`,
   which is deliberately not consulted for an update. Nothing on `mtd5` changes
   until both files hash correctly.
2. **Make room on `mtd5`.** Remove the old `core.sqfs` (its directory
   `/kernel6/packs/<old id>/`). The stage-2 kernel, the boot pointers and the
   dongle pack stay untouched, so the hub is still bootable from this moment on.
3. **Write the new pack** under its own ID (`stage-pack.sh --name core
   --expect <new ID>`), which publishes it by `mv` after hashing the copy.
4. **Stage the new stage-2 bundle** (`stage-stage2.sh`): with the old pack gone
   there is room for the new `kernel.uImage` beside the old one, and
   `stage-stage2.sh` writes `active` last (`active.new` → `sync` → `mv` → `sync`
   → readback), keeping the old bundle as `previous` when it still fits.
5. **Reboot.** The loader verifies the new stage-2, kexecs it, and `/init`
   verifies the new pack by SHA-256 and mounts it by loop.

**What a power cut does, step by step (Option B, stated exactly):**

| cut during | `mtd5` state | next boot |
| --- | --- | --- |
| step 1 | unchanged | normal boot, old kernel and old pack |
| step 2 (old pack half-deleted) | old stage-2 + boot pointers intact, no complete core pack | loader verifies the old stage-2 and kexecs it; `/init` finds no pack with its ID and no extracted set, loads the embedded recovery set and enters the recovery root. Bootable, no red-LED halt. |
| step 3 (new pack half-written) | old stage-2 + a partial new pack | same: recovery root |
| **mixed state** (old pack deleted, new pack written, new stage-2 and pointer not yet) | **old stage-2 still `active`, new pack under an ID the old image does not know** | **the old stage-2 boots; `/init` hashes the pack, it does not match the old image's `CORE_PACK_ID`, so the pack is never mounted and never loaded; the embedded recovery set is loaded and the hub enters the recovery root, WPA2 only** (no supplicant can be borrowed from `mtd5`, so there is no Wi-Fi and no USB gadget console either). Covered by `qemu_test.sh pack wrongid`. |
| step 4 before the pointer rename | old stage-2 still `active`, new bundle present | old stage-2 boots; the new pack is not this image's ID, so the same recovery root until the update is finished |
| step 4 during the rename | `active` is either the old or the new ID (the rename is atomic; the readback check fails loudly otherwise) | old or new stage-2, never a torn pointer |

The invariant: **a pack update never removes the stage-2 kernel or the boot
pointers**, so the loader can always find a kernel and the hub always boots 6.18.
A half-finished update degrades to the recovery root, never to "no bootable
stage-2 and no way back".

**Finishing an interrupted update.** Re-run the same update from the recovery
root: it needs the stage-2 bundle and the pack again, and it verifies both before
it writes anything. Be clear about what that costs today: in the mixed state no
module set verifies, so the recovery root is **serial-only** — the embedded
rescue set has the Wi-Fi stack but no supplicant and no gadget-serial modules, so
the console is `ttyATH0` (the J2 pads) and nothing else. That is the same
serial-only recovery the empty-store case already has (`store missing` in
`qemu_test.sh store`); it is not a new failure mode, but it *is* the one state
this update path can leave behind, and finishing it without the J2 console needs
the gadget-serial modules embedded in the rescue set — a follow-up, not part of
this change. The hub is never bricked and stock 2.6.31 in `mtd2` is untouched
throughout.

**What is given up.** With packs, the one-slot loader's `previous` slot cannot be
*kept* across a store update: after the update `mtd5` holds one stage-2 bundle,
one `core.sqfs` and one `dongle.sqfs`, and there is no room for a second
stage-2 bundle. `stage-stage2.sh` writes `previous` while the old bundle is
still there, so a rollback to the previous kernel works until the next update;
after that, rolling back means re-staging the previous bundle (and its pack)
from the update media. The dongle pack is optional and never affects boot:
losing it only disables the USB dongle features until it is restaged.

**Port service** (`payload/scripts/usb_port_service.sh`, 6.18 only):`ensure-host` applies the port policy (gadget by default; host only in
`host` mode, or in `auto` when a host feature is enabled and no PC configured
the gadget in 15 s; powered OTG Y-adapter, everything connected before
power-on). `eth` loads the Ethernet drivers and runs DHCP, preferring the
wired route while Wi-Fi stays associated as the safety net (on 6.18
`usb_eth_service.sh start` delegates here). `storage` mounts the first USB
partition at `/mnt/usb-storage` (`noexec,nosuid,nodev`, never auto-executed).
`wifi` promotes the dongle to `ath0` and renames the built-in radio `ath9`
(fallback/recovery AP; `recovery_ap.sh` prefers `ath9` when present).
`ble` loads `btusb` only after `hci0` exists, so the dongle comes up as
`hci1` and is kept down for `codex_ble`; `hal`'s `hci0` is
untouched. It now fails loudly if `hciconfig hci1 down` cannot bring `hci1`
down, which under `hciops` would mean `bluetoothd` already holds it and
`codex_ble` could not bind it. Once `codex_ble` has claimed `hci1`, `bluetoothd`
still sent it one command through a raw socket (`0x1004`), and NimBLE took the
answer for its own: a host reset on every start and sometimes a crash.
`patches/0012` makes the kernel refuse raw-socket packets to a claimed
controller (`-EBUSY`); only `bluetooth.ko` changes.

**BlueZ `Write Class` (`bluetoothd -P mgmtops`, 6.18 only).** Stock
`/etc/init.d/rcS` runs `/usr/sbin/bluetoothd` with no arguments one second
before `hal`. On 6.18 (`MGMT ver 1.23`) BlueZ 4.101's `mgmtops` plugin
reverts hal's `Write Class` `0x002540` (HID keyboard) to `0x000100`
(computer) on every write; with the plugin disabled (`-P` is BlueZ 4.101's
`--noplugin`, verified against the stock binary's option table) `bluetoothd`
uses `hciops`, the 2.6.31 behaviour, and the class sticks. `/init` never
modifies the squashfs: it bind-mounts the real binary to
`/ram/bluetoothd.real`, then bind-mounts a three-line `/bin/sh` wrapper
(`initramfs/bluetoothd-wrapper.h`) over `/usr/sbin/bluetoothd` that execs it
with `-P mgmtops "$@"`. The first mount has to be made on
`/newroot/ram/bluetoothd.real`: `/ram` is already bound into the new root by
then, and later mounts on the old `/ram` are not visible there. `bluetoothd`
therefore never starts in `mgmtops` mode and never races `hal`; stock 2.6.31
does not run this initramfs and is untouched. Host test:
`tests/bluetoothd_wrapper_test.sh`; the `layout-r` gate runs the wrapper.


**GPL (H).** A release carrying this image must ship, for the exact build:
the Linux 6.18.65 tarball and notices, patches 0001-0009, `drivers/`
sources, the DTS, `initramfs/` sources, the final `.config` plus
`sprint1b/sprint1b-size/sprint1c/sprint1e/sprint2/loader` fragments,
`ksyms-extmod.txt`, `build.sh`/`docker.sh`/`Dockerfile`, `validate.py`,
the staging tools (`stage-module-set.sh`, `stage-dongle-set.sh`,
`stage-stage2.sh`, `mtdflash.c`) and this README; the pinned wpa_supplicant/musl/libnl-tiny
sources for the supplicant; and the firmware licences
(`LICENSES/LICENCE.mediatek`, `LICENSES/LICENCE.rtlwifi_firmware.txt` from
linux-firmware at the pinned commit, ISC for wireless-regdb) next to the
dongle set. See "Licence and credit" below.

## Sprint 1g: versioned modules on `mtd5`

`build.sh hub` produces `out/k6s1e-modules.tar` alongside the uImage. The
archive becomes `/kernel6/sets/<id>` on the cache filesystem: all 61
modules, the nl80211 supplicant, `load.list`, and `SHA256SUMS` in load order.
The ID is the SHA-256 of that manifest and is embedded in `/init`. The
kernel release string is unchanged; it does not identify an ABI on its own.

`/init` mounts `mtd5` read-only at its private `/mnt/k6-store`, checks the
manifest and every file before loading any cache module, copies the supplicant
to RAM, then unmounts it before stock init. Logitech's `/cache` is a different
path. Staging uses an exclusive lock and a short-lived, private mount
namespace. It reuses unchanged files by hard link and publishes the manifest
after verifying and syncing the files. A cut or a full cache leaves the new
set unpublished and the old set bootable. A retry verifies an already
published set, or rebuilds only the requested set if incomplete or damaged.

If the cache is missing, damaged or contains a different set, `/init`
loads the image's embedded ath9k/crypto modules and WPA2-PSK supplicant
and goes to the recovery root. With readable `mtd4` and the existing
credentials, it associates as `ath0`, gets a DHCP lease, and starts
key-only Dropbear. `/var/k6-module-store-unavailable` names the expected
set. Stock services and installs are disabled in this mode; `mtd4` is
available at `/mnt/mtd4`. If its Wi-Fi configuration or SSH keys cannot be
read, use serial recovery. No modules from another build are loaded.

### WPA3/PMF supplicant (wolfSSL backend)

The module-store supplicant (`normal` and `ap` variants in `build.sh`) is
built with `CONFIG_TLS=wolfssl`, `CONFIG_SAE=y` and `CONFIG_AP=y` against
pinned wolfSSL 5.9.4 (GPLv3; see `third_party/wolfssl-5.9.4/` in the hub
repo for the corresponding-source entry). Stripped it is 1,253,548 bytes,
about 264 KB larger than the previous internal-TLS WPA2-only build;
staging the set that carries it costs correspondingly more mtd5 space, so
preflight the free space before staging. The embedded rescue supplicant
stays internal-TLS and WPA2-only on purpose: when the store cannot be
used, recovery still has a known-good WPA2 stack **that cannot read an
SAE profile**. A hub saved with WPA3-only therefore relies on the
button-started recovery hotspot (the Melodious recovery AP above) when
its network fails; the web/portal Wi-Fi pages say so when WPA3-only is
picked. Transition-mode profiles keep a PSK too, but the rescue parser
rejects a file that mentions `sae_password`/`key_mgmt=... SAE` at all, so
do not rely on transition for rescue either.

`/init` feature-detects nothing by itself; instead, once the verified
store supplicant is bound over `/usr/sbin/wpa_supplicant`, it writes
`/ram/codex-wpa3-capable` on the `/ram` tmpfs (bind-mounted into the new
root). That marker is the signal `codex_webui`/`codex_portal` use —
together with a 6.x kernel release — to offer WPA3 at all: this image
only ever ships together with the wolfSSL supplicant in its store, and
the marker is RAM-backed, so a rollback to an older image or to stock
removes it. QEMU: `qemu/qemu_test.sh wifi3` exercises WPA2, transition
(SAE preferred), WPA3-only (H2E and hunting-and-pecking APs) and
strict-WPA3-must-not-downgrade on `mac80211_hwsim`.

### Stage a set

Copy the uImage, `out/k6-stage`, `tools/stage-module-set.sh` and the
archive to a RAM-backed directory on the hub. Verify the uploaded image and
archive against the Mac. Set `id` to the contents of `out/k6s1e-module-id`.
In recovery, set `bb` to the running root's `/bin/busybox` (the complete
1.37; the stock 2.6.31 root has no wc/readlink and cannot run these tools).

```sh
: "${bb:=/bin/busybox}"
"$bb" tar -xf k6s1e-modules.tar
BUSYBOX="$bb" ./k6-stage ./stage-module-set.sh "./$id"
```

Keep the current and previous sets. These are separate directories even
when files share an inode; restage through the tool rather than editing
files in place. If a future update needs space, export and verify any set
older than both before removing it from a private maintenance mount.
`ce123215` predates the cache reader. To boot it after the move, restore its
saved legacy modules to `/data/kernel6/<release>/` before booting it.

**Hub 2 migration gate:** the installed `ce123215` device tree marks `mtd5`
read-only (`/sys/class/mtd/mtd5/flags` is `0x800`, without `MTD_WRITEABLE`),
and that kernel (`CONFIG_TRIM_UNUSED_KSYMS=y`) exports no MTD symbols, so
stock `mtd-rw` cannot load. `tools/mtd-rw/` is a modified `mtd-rw` for that
one kernel (owner-approved): it calls `get_mtd_device`/`put_mtd_device` at
their `ce123215` addresses, refuses to load unless the code there (and
`linux_banner`) matches the image's own bytes, and sets `MTD_WRITEABLE` on
`mtd5` only, if it is labelled `cache` and is `0x500000` bytes. The change is
in RAM; `ce123215` has no module unloading, so a reboot clears it.

```sh
# on the Mac: the expected bytes come from the installed uImage itself
./docker.sh tools/mtd-rw/build.sh hub UIMAGE CONFIG SYSTEM_MAP /k6s1b/out/sprint1g/mtd-rw
# on the hub, before staging
insmod ./mtd-rw-ce123215.ko
```

`qemu_test.sh mtd-rw` proves it on the malta kernel with read-only data and
cache: a build with one flipped byte is refused with every flag unchanged;
the matching build sets the flag on `mtd5` only; a set is staged; a fresh
boot re-verifies it read-only; only `mtd5` changed. Stage, reboot, verify
the set read-only, then flash. Keep the old `mtd4` module directory until
the new image has booted normally and passed the hardware checks.

### Hub 2 (2026-12-07): staged, flashed, verified

- `mtd-rw` on `ce123215`: code matched, `mtd5` flags `0x800` → `0xc00`, no
  other partition changed. Set `e6a9f1d1…` staged (63 files verified); after
  a reboot (flags `0x800` again) all 63 matched from a read-only mount.
- Flashed `a663884e…` (1,943,145 bytes): tail to `kernel2`, head to `kernel`,
  every block verified; readback prefix equals the image, rest `0xFF`
  (`mtd1 de45b982…`, `mtd2 282e4281…`; U-Boot and `mtd5` unchanged).
- After the owner's power cycle: `module store e6a9f1d1… verified on mtd5
  (61 modules)`; `/proc/net/wireless` present and no hal Wi-Fi errors; hal's
  `pairing_on` turned on `ISCAN` (no raw HCI); three 1 s `ir.test` runs,
  1,338 I2S interrupts each, no DRAIN timeout; `hw-regression` safe tier
  passes services, web app, engine, hal and Bluetooth. `jitterentropy_rng.ko`
  fails to load, as it did on `ce123215`.
- The old `/data/kernel6` set was removed after a verified `mtd4` backup:
  `mtd4` free went from 368 to 2,460 KiB; `mtd5` has 1,620 KiB free (was
  3,788 before staging).

### Space and stock behavior

The cache backup contains the 960 KiB stock kernel copy and five crash
logs. The existing files account for 1,071,506 bytes of compressed JFFS2
inode payload; the legacy modules/supplicant on `mtd4` account for
2,123,229 bytes. With the verified live partitions in QEMU (`capacity`),
`mtd5` went from 3,788 to 624 KiB available after storing both full Hub sets
and retaining the previous cache files. `mtd4` went from 372 to 2,516 KiB
available after removing the old module directory. The floor is 1,536
KiB: budget 512 KiB for a larger configuration (for example 15 devices,
20 activities and learned IR, versus Hub 2's 7 KiB of resource files)
and 1 MiB for updates and filesystem churn. The measurements are from JFFS2
on the flash copies, rather than the sizes of unpacked archives.

Stock 2.6.31 mounts `mtd5` at `/cache` via its own initramfs. That init
consumes `ota-update.zip` and `factoryreset`; the latter or holding the
reset button at boot erases **both** `mtd4` and `mtd5`. See
`re/reports/kernel.md` §5 and `re/ghidra/c/initramfs_init_annotated.c`
in the analysis workspace. Stock hal stages OTA files under `/cache`
(`re/reports/hal.md` §11); `re/luaworks/tasks/connectserver/transport/packagemgr.lua`
can run `rm -rf /cache/*`. Stock `rcS` removes the completed OTA zip, and
`rcS.local` and `libcrashlog` also write to `/cache`. `/etc/fstab` does not
mount any MTD partition. The 6.18 image does not run the stock initramfs's
OTA or reset logic. See the [stock restore notes](../../tools/hub2-recovery/README.md#cache-on-a-return-to-stock).

## Hub 2 validation (2026-12-06): Melodious on 6.18, radios, findings

Hub 2 finished validation on `ce123215`, a two-slot image with persistent
Melodious 2.5.0. The earlier `62b5f331` image used a RAM upper.

- **Data layer: now read-write (`initramfs/init.c`).** It was read-only: `mtd4` mounted read-only
  under a 12 MiB tmpfs upper, so every write (a Melodious install included) was lost at reboot.
  Now `mtd4` is mounted read-write and is the overlay's upper layer, as Harmony-NG's 6.18 `/init`
  does: at the first such boot its top level moves into `upper/` (a rename per entry, no copy;
  any entry left at the top by a cut-short boot moves next time), `work/` sits beside it, and
  `lowerdir` is the stock squashfs. JFFS2 xattrs are back on (overlayfs keeps its marks in
  them). In that image modules loaded from `upper/data/kernel6/<release>/`. Tested in QEMU from Hub 2's backup
  (`qemu_test.sh rw`): a write survived the next boot and only `mtd4` changed.
  The first writable image, `42f807e6`, enabled JFFS2 POSIX ACLs and changed `struct inode`;
  matching exported symbols did not prevent the old `overlay.ko` from crashing. `ce123215`
  keeps xattrs enabled and POSIX ACLs off.
- **IR learning does not work on 6.18 (not fixed; parked by the owner).** Stock
  `drivers/harmony_i2s.c` refused hal's 192-byte reads (`hornet_i2s_read: Invalid argument`), so
  `ir.cap` returned at once with no data. With the read fixed (below), `ir.loopback` passed 3 of 3
  (62,468 Hz) right after the module loaded, then returned 0 Hz after the first IR transmit.
  Through hal (`/api/capture`) no real remote press was ever captured. A standalone reader
  (`tools/i2s_rx_probe.c`) saw a remote once, aimed at the TOP of the hub with the clock left at
  the 1334 ns default, and saw nothing aimed at the front or back, or at hal's 1500 ns learn clock
  (`0x258000`). The last change (the clock ioctl no longer resumes an idle transmit DMA) is
  untested. Open: whether the receive DMA or the stereo block's receive side has to be set up the
  way `ath_i2s.ko` does after a transmit; where the sensor actually faces.
  **2026-12-11: audited register-by-register against the stock module — see
  `drivers/ATH_I2S_AUDIT.md`.** Two provable defects were fixed (`hi2s_open` rejected `O_RDWR`,
  which stock accepts on the mic ring; `hi2s_release` freed DMA memory the MBOX engine could
  still be writing, which is on the `ir.cap`/`ir.loopback` close path). The register and
  descriptor sequences otherwise match stock. The audit shows *when* the loopback fails — the
  two runs differ only in whether `I2S_FREQ` actually changes the divider, and therefore whether
  `i2s_reset()` runs under a running RX capture — but not *why*, and that path is identical in
  stock. The 1500 ns learn case cannot be the reset at all: hal sets the clock before the first
  read, so the RX DMA is not running yet. **No driver change was made for either symptom**;
  `ATH_I2S_AUDIT.md` §6 is a five-step hardware test to hand back. A host state-machine test
  (`tests/harmony_i2s_state_test.c`) now pins the register sequence so it cannot regress.
- **IR send works; hold needed driver fixes.** Single sends moved an LG TV's volume, on both the
  Harmony-NG driver and the fixed one. On the Harmony-NG driver a hold ended with `I2S_DRAIN`
  timing out after 10 s (`hornet_i2s_write_complete: can't complete ir`, the next command waited
  behind it). Fixed here: `I2S_START`'s loop bit replays the last write in the interrupt (as
  `ath_i2s.ko` does), `I2S_DRAIN` stops replay and restarts transmit before it waits. With those,
  a 1 s `ir.test` replayed in hardware 664 times and 18 drains finished, none timed out. A held key
  on a TV was not watched with the fixed driver.
- **RF works.** A Smart Control (16414) paired through the web app in 8 s; button presses reach
  hal (`rf_button_press_thread`) and the engine (`control.button?press/release`, code 200).
- **Bluetooth works once discoverable; a kernel bug stopped hal making it discoverable.** `hci0`
  comes up about 66 s after power-on (`bccmd` answered on try 5). The web app's keyboard pairing
  left the controller's Scan Enable at 0, so phones never saw "Harmony Keyboard". Cause (proven on
  Hub 2): 6.18's `hci_dev_cmd()` sends `&dr.dev_opt`, a `__u32`, as the one-byte parameter of
  `HCISETSCAN` (and `HCISETAUTH`, `HCISETENCRYPT`); on this big-endian CPU that byte is always 0.
  An HCI monitor (`tools/hcimon.c`) showed hal's request go out as `Write Scan Enable 00`;
  `HCISETSCAN` with `dev_opt` 3 left the chip at 0, with `0x03000000` it turned on page and
  inquiry scan. Upstream master has the same code. Fix: `patches/0008`. It changes only
  `bluetooth.ko` (`de843f7f…`; flashed `74b35f50…`): the kernel image is unchanged, so on its own
  this fix is an update of the modules on `mtd4`, not a kernel-slot write. With Scan Enable and Class
  written by raw HCI command, a phone paired (AUTH+ENCRYPT) and received "k6 test 123" exactly.
  Separately, the stock BlueZ 4.101 `bluetoothd` uses the kernel's management interface on 6.18
  (`MGMT ver 1.23`); with it, hal's Write Class did not stick (0x000100); with `-P mgmtops` (the
  2.6.31 behaviour) it did (0x002540). The phone still paired with the class written by hand, so
  this one is open, not a blocker.
  **2026-12-11: `/init` now bind-mounts a wrapper over `/usr/sbin/bluetoothd` that execs the real
  binary with `-P mgmtops "$@"` (see "BlueZ `Write Class`" above).** Until 2026-12-24 it mounted the
  binary where the running system could not see it, so `bluetoothd` never started (Hub 2,
  2026-12-23). Not yet exercised on Hub 2:
  that a phone still pairs and types with the class `0x002540` written by `hal` rather than by
  hand, and that `codex_ble` still binds `hci1` (`usb_port_service.sh ble` now reports a failed
  `hciconfig hci1 down` instead of swallowing it).
- **`/proc/net/wireless` is missing** (`CONFIG_CFG80211_WEXT` is not set). hal logs two errors
  every 5 s (`wifi_signal_strength_status: Can't open /proc/net/wireless`, about 35,000 lines a
  day into a 256 KB syslog ring) and the web app shows no Wi-Fi signal. Fix in `sprint1e.config`:
  `CFG80211_WEXT=y`. Built, **not flashed**: `f7debe2f…`, 1,198,644 bytes (+1,768; still both
  slots, no fallback); `validate.py` header, CRC and partition checks pass, QEMU stages not run.
  It goes with its own `k6s1e-data.tar` (`cfg80211.ko` changes, and the trimmed exports may move),
  so the image and the modules on `mtd4` have to be installed together. That earlier build
  predates the final persistent-data config.
- **The web app** answers on 8080; all 17 views load with no console error or failed request. The
  LED (`/api/led`) works. Wired Ethernet reports itself unavailable (built for 2.6.31).

## Data migration and recovery AP follow-up

`/init` now merges the flat and `upper/` layouts recursively before the
overlay is mounted. It never overwrites a different inode: non-conflicting
entries move with `RENAME_NOREPLACE`, a torn rename's duplicate link is
dropped, directories are recreated and merged, and free space is measured
with `statfs` before any move. If entries conflict or space is short, stock
init does not start; the recovery root lists each conflicting path in
`/var/k6-data-migration`. From that recovery root,
`/init resolve-data-conflicts` keeps both copies: the `upper/` copy stays
live and the flat copy is archived under `upper/.k6-flat-conflicts.<n>/`.
`qemu/qemu_test.sh migration` proves clean, already-migrated, mixed,
collision, low-space and power-cut/resumed layouts. The restore-to-stock
command now removes only the empty `upper/` and `work/` directories.

The Melodious recovery AP also works on the nl80211 radio: when there is no
MadWifi `wifi0`, `recovery_ap.sh` uses the AP-capable module-store
`wpa_supplicant` on `ath0`, and the monitor watches the Pimento `button`
sysfs file when present. `qemu/qemu_test.sh recovery-ap` exercises it.

## Sprint 1f: recovery when data cannot be mounted read-write

If `mtd4` cannot be mounted read-write or the persistent overlay cannot start,
`/init` logs the failure and stays in a dedicated recovery root. It never
starts stock init or mounts an alternative data layer. If `mtd4` can still
be read, recovery uses its existing Wi-Fi configuration and key-only
Dropbear credentials. The raw partition is exposed separately at `/mnt/mtd4`.
The marker `/var/k6-data-unavailable` tells both installers to refuse the
install. If `mtd4` is unreadable, Wi-Fi and SSH credentials may be
unavailable; use the serial recovery console.

For a return to stock, run `/init restore-stock-data` from the offline recovery
boot. It renames every entry from the JFFS2 `upper/` directory back to the
partition root and removes the empty `upper/` and overlay `work/`. See
[Hub 2 serial recovery](../../tools/hub2-recovery/README.md#restore-the-stock-data-layout)
for the planned SSH and serial entry points and the QEMU proof.

## Sprint 1e (2026-12-06): initial two-slot boot

- One slot does not fit: the networked image is 1,196,876 bytes against mtd1's 983,040 even
  with Wi-Fi, Bluetooth, overlayfs and the USB gadget as modules, TRIM_UNUSED_KSYMS and the
  trims in `sprint1e.config` (`size-trials/trial-1e-drastic.config`, no printk/BUG: 1,087,419).
  The image still spans mtd1+mtd2: **no stock fallback**; recovery is `tools/hub2-recovery/`.
- Modules and the nl80211 supplicant live at `/data/kernel6/<release>/` in the running system
  (`out/k6s1e-data.tar`, `load.list` in load order). Stage them from the stock kernel, then
  compare every file's MD5 on the hub (BusyBox md5sum has no -c). `/init` loads them before the
  overlay and copies the supplicant to RAM as executable.
- Hub drivers are Harmony-NG's (`drivers/`, GPL-2.0). `harmony_pimento` is changed for stock
  hal: input0 under /sys/devices/virtual (hal opens it unchecked), `usbdcp` from the stock GPIO
  21/7 probe, `tde` always 0 (a 1 sends stock rcS.local into a TDE reboot loop).
- `/init` quiets the console before stock init (the UART is the CSR8811 BCSP link), waits up
  to ~90 s for the chip to answer stock `bccmd` (on Hub 2 it answers ~60 s after power-on),
  and kills a `bccmd` stuck for 40 s. nolibc's sleep() is replaced: on MIPS O32 it slept
  microseconds (64-bit timeval to `_newselect`), so the 1d heartbeat spun at full CPU.
- **Nothing may touch J2 pad 2 while the hub runs**: an attached serial adapter (even unplugged
  from the Mac) blocks the Bluetooth chip's replies (UART rx:0).
- The libcrashlog crash is not a 6.18 problem: its exit() resolves libpthread's undefined-exit
  stub with its own gp; stock 2.6.31 does the same (`LD_PRELOAD=/lib/libcrashlog.so
  dbus-daemon --version` exits 139). Only hal's forking parent hits it; the preload stays.
- On Hub 2 (kernel 62b5f331): stock hal runs with RF (`/dev/rfspi`, CC2544 fw 39.0.10),
  Bluetooth (hci0 via stock bccmd/hciattach, RFCOMM), the Pimento LED/sysfs files, Wi-Fi/SSH,
  luaworks and the stock watchdog. Open: `/proc/net/wireless` (hal's signal strength,
  needs CFG80211_WEXT), IR/RF/BT not exercised with a remote yet, Melodious (codex_webui) is
  not installed on Hub 2 so nothing listens on 8080.


The uImage spans `mtd1` (`kernel`) and `mtd2` (`kernel2`), which together hold
1,966,080 bytes including the header. It uses the stock flash map and also
makes `mtd4` writable for data. U-Boot's second `bootm` points into the
image tail, so the stock slot-2 fallback is no longer available once installed.
The Sprint 1b one-shot header erase is disabled.

## Night mode for the front light (#279)

The Hub's light is a red and a green LED on two GPIOs, each on or off (the stock
driver and this one blink them with a timer). There is no brightness control, so
it cannot be dimmed. Logitech's `hal` redraws the light on every event, so on the
stock 2.6.31 kernel "off" would not stay off without patching `hal`, which this
project does not do. On 6.18 the light is this tree's own driver, so the gate
sits below `hal`.

**Driver files** (`drivers/harmony_pimento.c`, on `/sys/class/input/input0/`;
`led`, which `hal` writes, is unchanged):

| file | what it does |
| --- | --- |
| `night_mode` (rw, 0 or 1) | While 1, the light shows only the values in the table below that are marked shown. `hal`'s last value is kept, so turning it off shows that value again at once. |
| `led_find` (rw, 0 to 15) | "Find my hub". Shows that pattern for 10 s whatever night mode says, then returns to the `hal` state. 0 cancels. `hal` never writes it, and a `hal` write during the 10 s is kept but not shown until it ends. Melodious writes the red slow blink (3). |
| `led_shown` (ro) | The value the light shows now (after the filter and `led_find`). For tests. |

**What `hal` writes to `led`, and what night mode does with it.** Bits as the
stock driver reads them: bit 0 red lit, bit 1 red blinks, bit 2 green lit, bit 3
green blinks. Decoded from the stock driver (`re/ghidra/c/kernel_logitech.c`,
`led_store` and its timer callbacks, lines 1546 to 1662) and from every
`led_write_led()` call in `hal` (`re/ghidra/c/hal.c`; the same table is in
`drivers/harmony_pimento_policy.h`, which the driver, the host test and the QEMU
test share).

| value | light | what writes it | night mode |
| --- | --- | --- | --- |
| 0 | dark | the RF test loop only | dark |
| 1 | red solid | NetworkDown; ConfigSuccess or ConfigFailure with Wi-Fi down (outside extender mode); three state entry actions whose state is **Unknown** (NoConfig, UsbPower and Download are the candidates) | **shown** (error) |
| 3 | red slow blink | PairingStart (`pairing_start`); two more entry actions whose state is **Unknown** (Sync is a candidate) | **shown** (pairing) |
| 4 | green solid | NetworkUp; ConfigSuccess or ConfigFailure with Wi-Fi up, or in extender mode | off (idle) |
| 6 | green flash | IR fired in the Idle state with Wi-Fi up or in extender mode | off (IR fire) |
| 9 | red flash | IR fired in the Idle state with Wi-Fi down, and in the Start and UsbPower states | off (IR fire) |
| 10 | red and green alternating fast | pinned onto every `hal` write when factory data is missing | **shown** (hardware error) |
| 15 | red and green alternating slow | the TdeEnable state; pinned onto every `hal` write in factory test mode | **shown** (factory mode) |
| 2, 12 | red fast, green slow | the RF test loop only | off |
| 5, 7, 8, 11, 13, 14 | various | nothing found in `hal` | off, **Unknown** |

Night mode is a whitelist, so a value it does not list, **Unknown** ones
included, is dark. Which state each of the five state entry actions
(`0x43a20c` to `0x43a298`) belongs to is **Unknown**: they sit in data tables the
decompile does not name. Their values (15, 1, 1, 3, 3, 1) are in the table, and
both 1 and 3 are shown either way. The 6.18 driver draws 6 and 9 as the steady
colour, where the stock driver left the LED dark for about 0.3 s first; that is
not changed here.

**Persistence.** Melodious keeps the setting in `/data/codex/night_mode.conf` (`1`
or `0`, written only when it changes). `/init` reads it from the raw data
partition (`upper/data/codex/` once migrated) right after the overlay is mounted
and writes `night_mode` before stock init starts, so the light never shows green
through the boot. No file, or no `night_mode` file in the driver, leaves the
light as `hal` drives it. Recovery boots skip it.

**Tests.**

```sh
cc -Wall -Wextra -Werror -I drivers -o /tmp/pimento_policy_test tests/pimento_policy_test.c && /tmp/pimento_policy_test
./docker.sh build.sh malta          # builds the real driver and its stand-in GPIOs for the QEMU kernel
./docker.sh qemu/qemu_test.sh night
```

`tests/pimento_policy_test.c` is the truth table on the host. `qemu_test.sh night`
loads this tree's `harmony_pimento.c` unchanged on the QEMU malta kernel
(`qemu/pimento/harmony_pimento_qemu.c` stands in for the AR9330 GPIOs and reports
what the light physically shows), loaded by the real `/init` from a staged module
set. It checks the filter for all 16 values, that the light really stays dark
(no GPIO edges) through a green idle state and both IR flashes, red solid and
the pairing blink, the `led_find` bypass (it wins over `hal`, cancels, expires
after 10 s), restore on off, and over three boots that `/init` applies a saved
`1` before anything else writes the light, treats `0` as off, and changes only
`mtd4`.

**Not tested here:** the physical LEDs and `hal` on a hub. QEMU has no AR9330 GPIO
block and no `hal`, so the driver ran against a stand-in chip. A check on Hub 2
once its owner says so: dark room, night mode on, the light stays dark through an
IR activity, a Wi-Fi drop shows red, `find` lights it for 10 s, and a reboot keeps it.

## Build and validate offline

```sh
./docker.sh build.sh all
./docker.sh qemu/qemu_test.sh all
./docker.sh build.sh qemu-ap
cp ../../payload/bin/dropbearmulti out/qemu-dropbearmulti
./docker.sh qemu/qemu_test.sh recovery
./docker.sh qemu/qemu_test.sh store
python3 validate.py --out out --backup ~/Repos/harmony/hub2-flash-backup-2026-12-05
```

For `capacity`, point `BACKUP` at a private directory with the verified live
`mtd4.bin` and `mtd5.bin`, copies of the other five partitions, a
`SHA256SUMS.txt`, and `legacy-modules.tar` holding the previous image's
verified module payload in the same hash-named format. Run
`BACKUP=… ./docker.sh qemu/qemu_test.sh capacity` and add
`--require-capacity` to `validate.py`. The validator still uses `mtd1.bin`
and `hub-info.txt` from the stock backup.

`build.sh` pins Linux 6.18.65, BusyBox 1.36.1 (QEMU's filesystem probe only),
GCC 13.3.0, wpa_supplicant 2.11, musl 1.2.5 and Harmony-NG's libnl-tiny
revision. `Dockerfile` pins the
Linux host; `docker.sh` mounts the backup
read-only. `out/harmony-hub-k6s1e.uImage` uses the stock MIPS+LZMA header format
and Harmony-NG's load address. The validator checks the CRCs, addresses,
decompressed size, and the device tree embedded in the image. Build output and
the QEMU logs and tar are local and ignored. The tar contains data from the
backup and should stay local.

Malta QEMU (big-endian MIPS 24Kc, 4 KiB pages) maps the complete 16 MiB backup
into RAM with `phram` and the stock partition map. The `fs` test reads every
regular file on the original root, data and cache partitions and inventories
the Unionfs `.wh.*` files. `rw` boots the same built-in `/init` as the hub
image and checks persistence through `ttyS1`. `store` loads a real Malta
module from the cache, stages a second set and reboots the original image.
It checks both a damaged file and a mislabeled, internally valid set, with
WPA2 association, DHCP and key-only SSH in embedded recovery. `recovery`
presents an actual read-only `mtd4`, checks that stock init does not start,
and tests both stock restore entry points on copies.
QEMU does not emulate the Hub's AR9330 radio, SPI NOR controller, or USB gadget.

## Boot and config delta from the pinned Harmony-NG kernel

- `patches/0005` adds a bounded decoder for stock squashfs 4.0 LZMA in the
  OpenWrt/Atheros pcomp layout (five-byte header, raw LZMA1 with an end
  marker). The factory root does not need repacking.
- The built-in `initramfs/init.c` uses kernel nolibc. It mounts stock `mtd3`
  (squashfs) read-only and `mtd4` (JFFS2) read-write, and overlays the squashfs with
  `mtd4:upper` (work in `mtd4:work`; see the Hub 2 validation section). It hands PID 1 to stock `/sbin/init` and does not
  hand cache to stock userspace or implement the stock initramfs OTA/factory-reset logic.
  Unionfs `.wh.*` files are ordinary names to overlayfs; the validator
  lists each marker and the stock paths it would suppress.
- The stock `rcS.local` expects `ath0` and the vendor MadWifi driver (its
  `wlanconfig … wifi0` can fail harmlessly). The modular 6.18 ath9k,
  cfg80211 and mac80211 replace the 2.6.31 wireless modules. `/init`
  renames `wlan0` to `ath0` and bind-mounts
  a static WPA2-PSK supplicant using nl80211 at the path called by
  `rcS.local`. It reads `/etc/wpa_supplicant.conf` from `mtd4`; stock
  `ifup -a` runs DHCP on `ath0`. Dropbear uses the existing Melodious
  key-only wrapper and account. Wi-Fi is the SSH path; the USB ACM gadget
  exposes an independent local console.
- The device tree owns the command line (`MIPS_CMDLINE_FROM_DTB`) and starts
  ChipIdea in peripheral mode. The serial gadget and PHY modules expose
  `ttyGS0`; the initramfs starts a test-only root getty independently of
  stock inittab and scripts. Stock 2.6.31 modules cannot load on 6.18.
- `out/config-diff.txt` compares the built config with the pinned Harmony-NG config in the
  same source tree. The reasons for direct changes are in `sprint1b.config`,
  `sprint1b-size.config` and `sprint1c.config`. In the diff, the built-in
  console pulls in ChipIdea, libcomposite, configfs and the ACM/serial
  functions; Wi-Fi pulls in RF and crypto dependencies. Overlayfs,
  JFFS2 xattrs and initramfs are needed for the stock boot. Swap/zram,
  pstore support, extra partition types, host USB and the Bluetooth UART
  driver are outside this boot. `size-trials/` and patches 0006–0007 record
  Sprint 1b experiments and are not used by the Sprint 1c config.

## Hardware gate

Proceed only on Hub 2 after the offline gate and explicit owner approval.
Rebuild all modules from the image's exact config and tree. Compare every module
against the running set (unchanged files must match by MD5); compare vermagic
and the applicable struct layouts. `CFG80211_WEXT=y` changes the wireless ABI.
Stage and verify the new image's entire set, retaining the previous set,
before any flash write. On a read-only migration source, see the gate above.

The pre-Sprint-1 `mtd2.bin` and the `mtd1.bin` copied to slot 2 in Gate 1 are
different stock images; record both the planned restore hashes and the
current live hashes before the write. Copy the stock `mtd1.bin` to `/data`
if space permits. `tools/mtdflash.c` (build command in its header) only
opens `kernel` and `kernel2`, verifies each block and the full slot, and
pads a short tail with `0xff`.

Split the uImage at byte 983,040. Verify the whole upload and both fragments
in `/tmp`; install and verify the tail in `kernel2` before the head in
`kernel`. Read both slots back and compare the concatenated prefix over the
image length before the owner's power cycle. Restore stock before ending
the test unless the owner chooses otherwise. `tools/gadget_console.py`
logs the USB console from the Mac.

## Licence and credit

The GPL-2.0 kernel files from Harmony-NG come from
[`iranl/harmony-ng@fc6320b015cc2d452a1531294585236bf6cbf584`](https://github.com/iranl/harmony-ng/tree/fc6320b015cc2d452a1531294585236bf6cbf584/build/kernel6).
The origin headers identify the unchanged patches 0001–0004, config and
driver Makefile, and document the changes to the device tree and drivers.
Patch 0005 follows Linux `lib/decompress_unlzma.c` (Alain Knaff, Aurelien
Jacobs, Igor Pavlov) and OpenWrt's `crypto/unlzma.c` (Felix Fietkau).
The embedded supplicant is built from BSD-licensed wpa_supplicant,
MIT-licensed musl, and OpenWrt's LGPL-licensed libnl-tiny. `/init` also uses
the SHA-256 implementation from that pinned wpa_supplicant source.
`tools/mtd-rw/mtd-rw.c` is modified from Joseph C. Lehner's
[`jclehner/mtd-rw@e87767395a6d27380196702f5f7bf98e92774f3f`](https://github.com/jclehner/mtd-rw/tree/e87767395a6d27380196702f5f7bf98e92774f3f)
(GPL-2.0), the commit OpenWrt's packages feed pins; its origin header lists the
changes. It is a one-time migration tool for the `ce123215` kernel, not part of the image.
The image uses Logitech's stock userspace on the hub; it does not ship
Harmony-NG's userspace or the non-commercial `hub_btstack`.

If a kernel image or matching modules are published, provide the complete
corresponding source for that exact build under GPL-2.0, including the
[Linux 6.18.65 tarball](https://cdn.kernel.org/pub/linux/kernel/v6.x/linux-6.18.65.tar.xz)
and its licence notices; these patches, driver sources and Makefile, the
device tree, `initramfs/` sources, the final `.config` and all config fragments;
and `build.sh`, `docker.sh`, `Dockerfile`, `ksyms-extmod.txt` and the scripts used
to build, package and install the image and modules. Include the distinct
notices and corresponding source for any redistributable userspace binaries
shipped with it (`wpa_supplicant`, musl and libnl-tiny, as pinned in `build.sh`).
The stock firmware, backup images and per-hub credentials are not part of
the kernel source bundle.
