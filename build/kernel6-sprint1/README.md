# Sprint 1c: Linux 6.18 for Hub 2 with stock userland

The uImage spans `mtd1` (`kernel`) and `mtd2` (`kernel2`): 1,966,080 bytes
including the header. It uses the stock flash map and only those two MTD
partitions are writable under 6.18. U-Boot's second `bootm` points into the
image tail, so the stock slot-2 fallback is no longer available once installed.
The Sprint 1b one-shot header erase is disabled.

## Build and validate offline

```sh
./docker.sh build.sh all
./docker.sh qemu/qemu_test.sh all
python3 validate.py --out out --backup ~/Repos/harmony/hub2-flash-backup-2026-12-05
```

`build.sh` pins Linux 6.18.65, BusyBox 1.36.1 (QEMU's filesystem probe only),
GCC 13.3.0, wpa_supplicant 2.11, musl 1.2.5 and Harmony-NG's libnl-tiny
revision. `Dockerfile` pins the
Linux host; `docker.sh` mounts the backup
read-only. `out/harmony-hub-k6s1c.uImage` uses the stock MIPS+LZMA header format
and Harmony-NG's load address. The validator checks the CRCs, addresses,
decompressed size, and the device tree embedded in the image. Build output and
the QEMU logs and tar are local and ignored. The tar contains data from the
backup and should stay local.

Malta QEMU (big-endian MIPS 24Kc, 4 KiB pages) maps the complete 16 MiB backup
into RAM with `phram` and the stock partition map. The `fs` test reads every
regular file on the original root, data and cache partitions and inventories
the Unionfs `.wh.*` files. `boot` uses the same built-in `/init` as the hub
image, an emulated 802.11 radio, and a serial shell on `ttyS1`. It checks the
stock boot, overlay contents, Dropbear listener, and the supplicant control socket, then
compares all 16 MiB of the emulated flash byte for byte. QEMU does not emulate
the Hub's AR9330 radio, SPI NOR controller, or USB gadget.

## Boot and config delta from Harmony-NG v4

- `patches/0005` adds a bounded decoder for stock squashfs 4.0 LZMA in the
  OpenWrt/Atheros pcomp layout (five-byte header, raw LZMA1 with an end
  marker). The factory root does not need repacking.
- The built-in `initramfs/init.c` uses kernel nolibc. It mounts stock `mtd3`
  (squashfs) and `mtd4` (JFFS2) read-only and overlays `mtd4:mtd3` with a
  tmpfs upper/work pair. It hands PID 1 to stock `/sbin/init` and does not
  mount cache or implement any stock initramfs OTA/factory-reset logic.
  Unionfs `.wh.*` files are ordinary names to overlayfs; the validator
  lists each marker and the stock paths it would suppress.
- The stock `rcS.local` expects `ath0` and the vendor MadWifi driver (its
  `wlanconfig … wifi0` can fail harmlessly). The stock supplicant rejects
  `-Dwext`; built-in Harmony-NG ath9k, cfg80211 and mac80211 replace the
  2.6.31 wireless modules. `/init` renames `wlan0` to `ath0` and bind-mounts
  a static WPA2-PSK supplicant using nl80211 at the path called by
  `rcS.local`. It reads `/etc/wpa_supplicant.conf` from `mtd4`; stock
  `ifup -a` runs DHCP on `ath0`. Dropbear uses the existing Melodious
  key-only wrapper and account. Wi-Fi is the SSH path; the USB ACM gadget
  exposes an independent local console.
- The device tree owns the command line (`MIPS_CMDLINE_FROM_DTB`) and starts
  ChipIdea in peripheral mode. Built-in serial gadget and PHY expose
  `ttyGS0`; the initramfs starts a test-only root getty independently of
  stock inittab and scripts. Stock 2.6.31 modules cannot load on 6.18.
- `out/config-diff.txt` compares the built config with Harmony-NG v4 in the
  same source tree. The reasons for direct changes are in `sprint1b.config`,
  `sprint1b-size.config` and `sprint1c.config`. In the diff, the built-in
  console pulls in ChipIdea, libcomposite, configfs and the ACM/serial
  functions; built-in Wi-Fi pulls in RF and crypto dependencies. Overlayfs,
  tmpfs xattrs and initramfs are needed for the stock boot. Swap/zram,
  pstore support, extra partition types, host USB and the Bluetooth UART
  driver are outside this boot. `size-trials/` and patches 0006–0007 record
  Sprint 1b experiments and are not used by the Sprint 1c config.

## Hardware gate

Proceed only on Hub 2 after the offline gate and explicit owner approval.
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

Linux 6.18.65 and Harmony-NG (`iranl/harmony-ng` v4.0.0) device tree, config
and patches 0001–0004 are reused with their headers and GPL-2.0 licensing.
Patch 0005 follows Linux `lib/decompress_unlzma.c` (Alain Knaff, Aurelien
Jacobs, Igor Pavlov) and OpenWrt's `crypto/unlzma.c` (Felix Fietkau).
The embedded supplicant is built from BSD-licensed wpa_supplicant,
MIT-licensed musl, and OpenWrt's LGPL-licensed libnl-tiny.
The image uses Logitech's stock userspace on the hub; it does not ship
Harmony-NG's userspace or the non-commercial `hub_btstack`.
