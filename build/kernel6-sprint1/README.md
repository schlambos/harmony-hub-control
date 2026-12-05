# Kernel6 Sprint1b: Linux 6.18 for Hub 2's stock "kernel" slot (mtd1 only)

Branch `feat/kernel6-sprint1` (PR #319). Linux 6.18.65 with Harmony-NG v4.0.0's config, device
tree and patches, changed only where this boot needs it. The image goes in `mtd1` (960 KB) and
must boot Logitech's stock root partition (`mtd3`, squashfs 4.0 LZMA) **unchanged**. Rules:
only `mtd1` is ever written; `mtd0`, `mtd2` (the stock fallback), `mtd3`, `mtd4`, `mtd5` and
`mtd6` never are.

**Status (2026-12-05): Gate 2 fails on item 1 (size) and stops there; nothing was flashed.**
Every other item passes off-hub. See "Size" below and `~/Repos/harmony/KERNEL_SWAP_SPRINT1B_REPORT.md`.

## Files
| File | What |
|---|---|
| `build.sh` | Linux build: `hub` (uImage for mtd1), `malta` (QEMU test kernel), `busybox` (test initramfs). Pins Linux 6.18.65 (SHA-256), BusyBox 1.36.1 (SHA-256), GCC 13.3.0; fails if the image is over 0xF0000 bytes |
| `Dockerfile`, `docker.sh` | the pinned Linux host (Ubuntu 24.04 by digest, apt versions pinned) for macOS or Linux; the flash backup is mounted read-only |
| `harmony_hub.harmony-ng-v4.config` | Harmony-NG v4.0.0 `build/kernel6/harmony_hub.config`, unchanged |
| `sprint1b.config` | functional changes against it, one reason per line |
| `sprint1b-size.config` | size cuts against it, one reason per line |
| `size-trials/*.config` | further size trials (`EXPERIMENT=size-trials/<x>.config build.sh hub`) |
| `ar9330_logitech_harmony-hub.sprint1.dts` | Harmony-NG v4.0.0 DTS with the stock partition table and the sprint1b changes |
| `patches/0001-0004` | Harmony-NG v4.0.0 kernel patches, unchanged (GPL-2.0) |
| `patches/0005-squashfs-legacy-lzma.patch` | read support for the stock root's squashfs LZMA format |
| `patches/0006-mtd-harmony-oneshot-test-boot.patch` | one-shot test boot (clears its own mtd1 magic) |
| `patches/0007-tty-harmony-getty-test-boot.patch` | getty on the USB serial console, started by the kernel |
| `qemu/` | off-hub tests: `qemu_test.sh fs|boot|oneshot`, `malta-test.config`, `fs_test_init.sh`, `qemu_run.py` |
| `validate.py` | Gate 2 checks on the built image (header, DTB inside the image, config) and the QEMU logs |
| `tools/mtdflash.c` | Gate 3 writer for the stock 2.6.31 Hub (mtd1 only, erase + write + verify; refuses any other partition) |
| `tools/gadget_console.py` | Gate 3 observer on the Mac (logs `/dev/cu.usbmodem*`, sends read-only commands) |

## Build and test (macOS with Docker Desktop, or Linux)
```
./docker.sh build.sh all                     # out/harmony-hub-k6s1b.uImage, out/vmlinux-malta, busybox
./docker.sh qemu/qemu_test.sh all            # out/qemu/*.log, out/qemu/stock-fs.tar
python3 validate.py --out out --backup ~/Repos/harmony/hub2-flash-backup-2026-12-05
```
`build.sh hub` exits 2 when the image does not fit `mtd1`; the other outputs are still written.

## The stock root: squashfs 4.0, LZMA in the OpenWrt/LSDK layout
`unsquashfs -s mtd3.bin`: squashfs 4.0, compression id 2 (lzma), 128 KB blocks. The stock kernel
(`release-inputs/Harmony.hub.4.3.48.mips-linux-2.6.31.tar.zip`: `fs/squashfs/*`,
`crypto/unlzma.c`) is OpenWrt's 2009 "pcomp" squashfs: each block is a 5-byte header (properties
`0x6d` = lc 1, lp 2, pb 2; dictionary size) and a raw LZMA1 stream with an end marker; no
uncompressed size. Mainline never had it, and the kernel's MicroLZMA decoder rejects the end
marker. `patches/0005` adds `CONFIG_SQUASHFS_LZMA`: `fs/squashfs/lzma_wrapper.c`, a bounded,
re-entrant LZMA1 decoder (after `lib/decompress_unlzma.c`; every input read, output write and
match distance checked). Checked in userspace against Python's `lzma` on the stock metadata and
data blocks, 300 random corruptions under ASan/UBSan (all rejected, no fault), then in QEMU (below).

## Off-hub tests (QEMU malta, big endian, 24Kc, 4 KB pages like the Hub)
The 16 MB flash backup is loaded into guest RAM (`-device loader`) and `phram` makes it an MTD
device that the stock `mtdparts` split: `/proc/mtd`, `mtd0`-`mtd6` and `mtdblock3` are the Hub's.
- `fs`: `mount -t squashfs -o ro /dev/mtdblock3`: OK, 314 files read, 0 errors, MD5 of
  `/bin/busybox`, `/lib/*`, `/usr/bin/hal`, `/opt/lib/luaworks.so` equal to the live Hub's.
  `mount -t jffs2 -o ro` of `mtd4` (data): OK, 1,167 files, 0 errors; `mtd5` (cache) too. No
  squashfs/JFFS2 errors. MD5 of all seven partitions read in the guest before and after equal the
  backup's.
- `boot`: `root=/dev/mtdblock3 rootfstype=squashfs init=/sbin/init`, no initramfs. See the report.
- `oneshot`: with this uImage in `mtd1` exactly bytes 0x10000-0x10003 become 0; the stock image
  in `mtd1` is left alone.

Test-rig notes: `block2mtd` (MTD on a disk) hangs squashfs-on-mtdblock in blk-mq, hence `phram`;
malta_defconfig's 16 KB pages break the stock uClibc 0.9.30.1 loader (`MAP_FIXED` at 4 KB
addresses), hence 4 KB pages; QEMU malta passes at most 255 characters of command line.

## How the stock Hub really boots (found this sprint)
The stock kernel in `mtd1` carries an initramfs whose static `/init` mounts `mtd5` (cache) on
`/mnt/cache`, runs an OTA update (`/mnt/cache/ota-update.zip`) or a factory reset
(`/mnt/cache/factoryreset`) when asked (both erase flash), then mounts `mtd3` (squashfs), `mtd4`
(JFFS2) and a unionfs `dirs=/mnt/data=rw:/mnt/root=ro` as `/`, and runs `/sbin/init`. The stock
`/etc/init.d/rcS` mounts no flash partition (`mount -a`: proc, devpts, tmpfs). So:
- with `root=/dev/mtdblock3` nothing mounts or erases `data` or `cache` (Gate 2 item 4);
- userland then sees the factory root: no `/data`, no `/etc` changes from the data layer
  (Wi-Fi config, `tdeenable`, the root-SSH install). 6.18 has no unionfs; a later boot that wants
  `data` needs an initramfs (a read-only overlayfs of both layers, or a unionfs port).
- `/etc/inittab` is only `::sysinit:/etc/init.d/rcS`: no console shell (the stock kernel passes
  `console=none`), hence `patches/0007`.

## Device tree changes against Harmony-NG v4
| Change | Reason |
|---|---|
| `data` 10 MB + `state` 64 KB → `data` 5 MB @0x5f0000 + `cache` 5 MB @0xaf0000 | the stock map exactly (Gate 2 item 2) |
| `kernel2`, `root` `read-only` (with `u-boot`, `mfg`) | nothing on 6.18 may write mtd0, mtd2, mtd3, mtd6 |
| `bootargs = "console=ttyGS0,115200 root=/dev/mtdblock3 rootfstype=squashfs init=/sbin/init mem=64M"` | the whole command line (`MIPS_CMDLINE_FROM_DTB`): stock root, stock init, no initramfs, console on the USB gadget, not the UART (Bluetooth's) |
| USB `dr_mode = "peripheral"` (was `otg` + role set by Harmony-NG's rc.sh) | the gadget comes up from the kernel alone |

## Config diff against Harmony-NG v4 (`out/config-diff.txt`, from `scripts/diffconfig`)
Each option set in `sprint1b.config` / `sprint1b-size.config` carries its reason there. The other
lines of the diff follow from them:
- `USB_GADGET`, `USB_G_SERIAL`, `U_SERIAL_CONSOLE`, `USB_CHIPIDEA(_GENERIC)`, `PHY_ATH79_USB` → y
  pull in `USB_LIBCOMPOSITE`, `USB_F_ACM/SERIAL/OBEX`, `USB_U_SERIAL`, `CONFIGFS_FS`, `USB_COMMON`,
  `USB_ROLE_SWITCH`, `USB_ULPI_BUS`, `EXTCON` (m → y); `USB_CHIPIDEA_HOST`, `USB_EHCI_HCD` off take
  the EHCI sub-options away.
- `BLK_DEV_INITRD` off removes `INITRAMFS_*`, `RD_*`, `DECOMPRESS_XZ`; `OVERLAY_FS` off removes
  `OVERLAY_FS_*`, `FS_STACK`, `EXPORTFS`; `ZRAM`/`SWAP` off remove `ZRAM_*`, `ZSMALLOC*`, `LZ4_*`,
  `ZSWAP`, `MTD_SWAP`; `PSTORE` off removes `PSTORE_*`, `REED_SOLOMON*`; `JFFS2_FS_XATTR` off
  removes `JFFS2_FS_POSIX_ACL/SECURITY`, `FS_POSIX_ACL`; `SERIAL_AR933X` off removes
  `SERIAL_CORE*`, `SERIAL_MCTRL_GPIO`; `MAGIC_SYSRQ` off removes `MAGIC_SYSRQ_*`; partition
  options off remove the sub-partition types; `BLK_DEV_BSG` off removes `BLK_DEV_BSG_COMMON`.
- The ciphers Harmony-NG builds in for mac80211 become modules like mac80211 (`CRYPTO_*`,
  `CRYPTO_LIB_AES/GF128MUL` y → m).

## Size: Gate 2 item 1 fails
`mtd1` holds 983,040 bytes. Harmony-NG v4's build fills `kernel` + `kernel2` as one 1.875 MB
slot (`build_kernel6.sh` `SLOT_SIZE=0x1E0000`): its kernel was never meant for 960 KB.

| Build | uImage bytes | unpacked |
|---|---|---|
| Harmony-NG v4 + sprint1b.config | 1,648,716 | 5,058,984 |
| + sprint1b-size.config (committed) | 1,522,605 | 4,679,240 |
| + size-trials/trial-core (IPv4 kept) | 1,397,001 | 4,211,272 |
| + size-trials/trial-noinet (Unix sockets only) | 1,226,250 | 3,737,608 |
| + size-trials/trial-nonet (no networking) | 1,033,254 | 3,165,544 |
| + size-trials/trial-fit (no networking, no JFFS2, ...) | 947,168 (fits) | 2,896,424 |

Only a kernel without networking fits; the stock syslogd, dbus, hal and luaworks need sockets.
The owner chose to stop at Gate 2.

## Licence / credit
GPL-2.0: Linux 6.18.65; Harmony-NG (`iranl/harmony-ng`) DTS, `harmony_hub.config` and patches
0001-0004, kept with their headers; patches 0005-0007 are GPL-2.0 (0005 follows
`lib/decompress_unlzma.c`, Alain Knaff / Aurelien Jacobs / Igor Pavlov's LZMA SDK, and the stock
Logitech 2.6.31 source's OpenWrt `crypto/unlzma.c`, Felix Fietkau). Credit Harmony-NG in any kernel
source release. Not used: `hub_btstack` (non-commercial), Harmony-NG userland.
