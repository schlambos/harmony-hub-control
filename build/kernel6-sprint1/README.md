# Linux 6.18 for Hub 2 with stock userland

## Hub 2 validation (2026-12-06): Melodious on 6.18, radios, findings

Hub 2 finished validation on `ce123215`, a two-slot image with persistent
Melodious 2.5.0. The earlier `62b5f331` image used a RAM upper.

- **Data layer: now read-write (`initramfs/init.c`).** It was read-only: `mtd4` mounted read-only
  under a 12 MiB tmpfs upper, so every write (a Melodious install included) was lost at reboot.
  Now `mtd4` is mounted read-write and is the overlay's upper layer, as Harmony-NG's 6.18 `/init`
  does: at the first such boot its top level moves into `upper/` (a rename per entry, no copy;
  any entry left at the top by a cut-short boot moves next time), `work/` sits beside it, and
  `lowerdir` is the stock squashfs. JFFS2 xattrs are back on (overlayfs keeps its marks in
  them). Modules load from `upper/data/kernel6/<release>/`. Tested in QEMU from Hub 2's backup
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

## Sprint 1f: recovery when data cannot be mounted read-write

If `mtd4` cannot be mounted read-write or the persistent overlay cannot start,
`/init` logs the failure and stays in a dedicated recovery root. It never
starts stock init or mounts an alternative data layer. If `mtd4` can still
be read, recovery uses its existing Wi-Fi modules, configuration and key-only
Dropbear credentials. The raw partition is exposed separately at `/mnt/mtd4`.
The marker `/var/k6-data-unavailable` tells both installers to refuse the
install. If `mtd4` is unreadable, Wi-Fi modules and credentials may be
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

## Build and validate offline

```sh
./docker.sh build.sh all
./docker.sh qemu/qemu_test.sh all
./docker.sh build.sh qemu-ap
cp ../../payload/bin/dropbearmulti out/qemu-dropbearmulti
./docker.sh qemu/qemu_test.sh recovery
python3 validate.py --out out --backup ~/Repos/harmony/hub2-flash-backup-2026-12-05
```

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
image and checks persistence through `ttyS1`. `recovery` presents an actual
read-only mtd4 to `/init`, checks the marker and the absence of an overlay,
associates `ath0` with an emulated WPA2 AP and authenticates to recovery
Dropbear from inside the guest. It compares the flash copy byte for byte
after that boot and tests both restore entry points on separate copies.
QEMU does not emulate the Hub's AR9330 radio, SPI NOR controller, or USB gadget.

## Boot and config delta from the pinned Harmony-NG kernel

- `patches/0005` adds a bounded decoder for stock squashfs 4.0 LZMA in the
  OpenWrt/Atheros pcomp layout (five-byte header, raw LZMA1 with an end
  marker). The factory root does not need repacking.
- The built-in `initramfs/init.c` uses kernel nolibc. It mounts stock `mtd3`
  (squashfs) read-only and `mtd4` (JFFS2) read-write, and overlays the squashfs with
  `mtd4:upper` (work in `mtd4:work`; see the Hub 2 validation section). It hands PID 1 to stock `/sbin/init` and does not
  mount cache or implement any stock initramfs OTA/factory-reset logic.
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
against the running set; stage only the changed modules with verified rollback
copies. `CFG80211_WEXT=y` changes the wireless module ABI. Do not reboot with the
new module set and the old image, or flash when space is too tight to verify and
retain both sets.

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
MIT-licensed musl, and OpenWrt's LGPL-licensed libnl-tiny.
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
