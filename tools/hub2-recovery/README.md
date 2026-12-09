# Hub 2 serial recovery (U-Boot RAM boot)

This is how Hub 2 was brought back on 2026-12-06 after a cut-off kernel write left
U-Boot with no bootable kernel slot. Use it, unchanged, if a hub stops at the U-Boot
prompt or hangs in a kernel. The same loader is how a new kernel is tested from RAM
before it ever goes to flash.

The loader **never writes flash**. It types an image into RAM through U-Boot's
`mw.l` command and starts it with `bootm`. A restart puts the hub back on whatever
is in flash.

## What you need

- A CH340 USB-to-TTL adapter (tested: `1a86:7523`, jumper on **3.3 V**) and female
  Dupont wires. No soldering.
- The hub powered **from the same Mac** as the adapter (shared ground, so no GND wire
  is needed). On a wall charger there is no signal.
- Python 3 (stdlib only), macOS.

## The pads (J2)

J2 is a 2x5 grid of flat gold pads on the hub's board:

```
top row     2   4   6   8   10
bottom row  1   3   5   7   9
```

| Pad | Signal  | Adapter pin |
|-----|---------|-------------|
| 4   | hub TX  | RXD         |
| 2   | hub RX  | TXD         |

Contact on bare pads is the hard part. Hand-held or taped pins drop out; a 2.54 mm
pogo-pin test clip holds better. The loader survives lost contact (see below).

## Baud rate: 121,200, not 115,200

The hub's UART does not run at 115,200. At 115,200 the banner is repeatable garbage;
at 121,200 it decodes 100% clean (the CH340 then runs at 12 MHz / 99 = 121,212 baud,
which matches the hub's actual clock). macOS's `termios` can't set that speed, so
the loader sets it with `ioctl(fd, IOSSIOSPEED 0x80085402, 121200)` after
`tcsetattr`. A terminal program set to 115,200 will not work.

## U-Boot facts (U-Boot 1.1.4, prompt `ar7240> `)

- `bootdelay=0`, `bootargs=console=none init=/sbin/init`. It still prints
  `Hit any key to stop autoboot:  0` and checks once for a received byte. Start the
  loader first (it sends Ctrl-C every half second while it waits), then power the hub:
  a byte already waiting in the UART stops autoboot and gives the prompt
  (`mon1.raw`, 2026-12-06: `Hit any key ... 0` then `ar7240> <INTERRUPT>`).
- No `loadb`, `loady`, Ethernet or USB: the only way in is typing.
- Enter is answered with `\r\r\n` and the prompt; Ctrl-C prints `<INTERRUPT>` and
  discards the line.
- The environment is RAM-only (`setenv` works, `saveenv` is never used).
- It boots `0x9f010000` (`kernel`, mtd1) and falls back to `0x9f100000`
  (`kernel2`, mtd2) when the first image's CRC fails. A uImage longer than one slot
  spans both, and then there is no fallback.

## The loader

```sh
# read-only: prompt, version, bootargs, both flash headers
python3 -I uboot_ramboot.py check auto
# copy an image to RAM at 0x81000000 (about 20 min for ~950 KB), then bootm
python3 -I uboot_ramboot.py boot auto --image IMAGE --say --transcript load.raw
# image already in RAM from an earlier `load`: just boot it
python3 -I uboot_ramboot.py bootonly auto --delay-seconds 25
```

- Each `mw.l` line (8 words) is typed, U-Boot's echo is compared byte for byte, and
  only then is Enter pressed. On a mismatch it sends Ctrl-C (the line is discarded,
  nothing runs) and resends.
- A RAM marker (`setenv ldmark <crc>`) detects a hub restart mid-load and starts over.
- Lost contact or an unplugged adapter: it waits and resumes at the same word.
- `bootm` checks the full image CRC before booting, so a bad load can't boot.
- `--delay-seconds N` prints a memory dump before `bootm` to give time to lift the
  TXD wire (a floating RX pin can disturb the kernel's early boot).
- `--say` speaks progress (macOS `say`), useful while holding wires.

Mock test (no hardware; a fake U-Boot on a pty, covers echo errors, drops, deafness
and a mid-load restart): `python3 -I test_uboot_ramboot.py`.

## Restore stock after a RAM boot

If 6.18 has started using `mtd4/upper`, restore the stock data layout first.
The stock kernel only sees the top level of mtd4, including the saved Wi-Fi
credentials and SSH setup.

1. RAM-boot the stock kernel: `--image hub2-flash-backup-2026-12-05/mtd1.bin`
   (MD5 `faa75d3d1368718e5c43bbb1c7b934b6`, 951,019-byte uImage).
2. Wait for Wi-Fi and SSH (`192.168.0.235` for Hub 2). The stock root and data
   partitions are untouched by a kernel brick.
3. Copy `mtd1.bin` and `mtdflash` (`build/kernel6-sprint1/tools/mtdflash.c`, build
   line in its header) to `/tmp`, then:

   ```sh
   /tmp/mtdflash write kernel  /tmp/mtd1.bin
   /tmp/mtdflash write kernel2 /tmp/mtd1.bin
   md5sum /dev/mtd0 /dev/mtd1 /dev/mtd2
   ```

   `mtdflash` only opens `kernel`/`kernel2`, verifies every block and the full slot.
   Expected: `mtd0` `e8696770da56869ff85af6fc059357a2`, `mtd1` = `mtd2` =
   `faa75d3d1368718e5c43bbb1c7b934b6`. Show the full output; don't pipe it through
   `tail`.
4. Power-cycle and confirm it boots from flash on its own.

Never write `mtd0` (U-Boot) or `mtd6` (calibration). Never flash a hub that is
reboot-looping: get a stable boot (RAM boot if needed) first.

## Restore the stock data layout

The conversion command is:

```sh
/init restore-stock-data
```

It runs in the 6.18 recovery root, where raw mtd4 is mounted at `/mnt/mtd4`
and no overlay is using it. It renames all entries in `upper/`, including
hidden files and dangling symlinks, into the partition root. It removes the
empty `upper/` and the overlay's `work/`. Completed moves stay complete
across a cut; rerun the same command. If a JFFS2 rename left two names for
the same non-directory inode, the command drops the old link only. A
conflicting entry is reported and preserved. If the filesystem itself
reports a torn directory rename with two parents, preserve the partition
and resolve the JFFS2 error before continuing. The command moves existing
entries as-is; it does not translate overlayfs metadata into Unionfs whiteouts.

### Cache on a return to stock

`/init restore-stock-data` leaves `mtd5` alone. On ordinary stock boot the
2.6.31 initramfs mounts it as `/cache` and looks for `ota-update.zip` and
`factoryreset` at the top level. The module sets need no clear or format for
stock to boot. Keep a copy off the hub before using stock firmware updates
or package installation: stock software can clear the cache directory, and
a stock factory reset erases all of `mtd4` and `mtd5`. If the sets leave too
little space for a stock update, remove just `/cache/kernel6/sets` after
backing it up. The stock kernel copy and crash logs can stay.

### Planned from a running Sprint 1f or later kernel

Before starting, have the stock kernel image and `mtdflash` ready. Back up
mtd4. Over SSH, mount the raw data partition temporarily and leave the
restore request at its top level, outside the live overlay:

```sh
set -e
raw=/var/volatile/stock-restore
mkdir "$raw"
mount -t jffs2 /dev/mtdblock4 "$raw"
: > "$raw/.restore-stock-data"
/data/codex/bin/busybox-extra sync
umount "$raw"
/sbin/reboot
```

Reconnect with the existing SSH key after DHCP. Check `/var/k6-restore-ready`
and run the conversion command. The request remains at the top of mtd4 so
a power cut before booting stock returns to recovery without rewrapping the
data. Preserve the request until stock boots; then it can be removed from
the stock root. To cancel **before conversion**, remove the request from
`/mnt/mtd4` and reboot. After conversion, finish booting stock before clearing
the request.

### Serial recovery when the installed 6.18 cannot boot

Use a known-good Sprint 1f or later source checkout to prepare a RAM-boot-only
image. In that checkout's `build/kernel6-sprint1/ar9330_logitech_harmony-hub.sprint1.dts`,
set the existing `chosen` bootargs to
`console=ttyATH0,115200 rdinit=/init mem=64M sprint1f.restore=1`; build locally
with `./docker.sh build.sh hub`. Use `uboot_ramboot.py boot` with that uImage.
The restore flag enters the offline recovery console without loading the
hub's on-disk modules. Keep the adapter on J2 for the `ttyATH0` recovery shell.
Run `/init restore-stock-data`, then follow the stock RAM-boot recipe above.
The RAM-boot-only image is not a flash image.

The kernel's `qemu/qemu_test.sh recovery` exercises both restore entry points
on copies of Hub 2's data, including a partial move, a duplicate link, a
name collision and a second invocation. It does not run the command on Hub 2.
