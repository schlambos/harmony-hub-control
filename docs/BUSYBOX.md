# BusyBox on the hub

## 3.0: one complete BusyBox 1.37.0

A 3.0 hub runs everything on one modern BusyBox: 3.0's Layout R slim root
(mtd3) carries the complete 1.37.0 build as `/bin/busybox`, with every applet
link at the stock location (`/bin`, `/usr/bin`, `/sbin`, `/usr/sbin`). It
replaces both the stock Logitech BusyBox 1.13.4 and the old gap-filling
`/data/codex/bin/busybox-extra`:

- PID 1 (`/init`) hands over to the stock `/sbin/init` -> BusyBox;
- the stock `rcS`, `inittab`, `rcS.local` and `udhcpc` default script run on
  `ash`;
- every Melodious script (`init.sh`, `usb_port_service.sh`,
  the services and the desktop updater) uses the plain commands, with no
  `$BB`, `ls -l` size tricks or `which` workarounds. One exception: the
  updater's hub-side `hub_update.sh` also runs over SSH on 2.x hubs, where
  only the stock 1.13 applets exist, so its `size_of`/`link_target_of`
  helpers keep the `ls -l` forms (`wc`/`readlink` are busybox-extra applets,
  retired here).

The applet list is [`third_party/busybox-1.37.0/applets.txt`](../third_party/busybox-1.37.0/applets.txt)
(135 applets, generated from the built binary). It includes `ash`/`sh`,
`init`, `udhcpc`, `sed`, `awk`, `mkdir`, `insmod`, `rmmod`, `lsmod`,
`losetup`, `sha256sum` (with `-c`), `wc`, `readlink`, `command` (an ash
builtin), `ls -t`, `ip`, `mount`, `flock`, `tar`, `wget` and `vi`. Servers
(`httpd`, `telnetd`, `ftpd`, `tftpd`, `udhcpd`) are not built; `nc` is the
client only (no `-l`, no `-e`).

The binary is static MIPS32 big-endian, built reproducibly with the pinned
Zig 0.16.0 (musl) and one patch; the configuration is
[`busybox.config`](../third_party/busybox-1.37.0/busybox.config). It replaces
the stock 332 KB binary with 777,512 B (924,520 B untrimmed) in the read-only
squashfs-xz image: 135 feature options nothing uses are off (unicode, xz/lzma/
bzip2 archive autodetect, the TLS/wget-https stack, volumeid probes except the
swap signature, vi/less/top/editing extras) while every
applet and the stock scripts' behaviour is kept. mtd3 carries it in 3,136 KiB
(2,944 + 3 erase blocks), and removing `busybox-extra` from mtd4 more than
pays that back on Hub 1 (see
[`build/kernel6-sprint1/README.md`](../build/kernel6-sprint1/README.md)).

Two `syslogd` options must stay off, as in the stock build, or the hub has no
system log. With `FEATURE_SYSLOGD_CFG`, `syslogd` quits on Logitech's
`/etc/syslog.conf`, which is a shell fragment. With `FEATURE_REMOTE_LOG`,
1.37.0 drops every message it receives (fixed upstream in 1.38.0). Without
`syslogd`, Logitech's engine crashes at the next error or warning it logs.
`tools/ci/check_busybox_applets.py` fails if either option is turned back on.

## Source and licence

BusyBox is GPL-2.0. The binary is built from the upstream 1.37.0 release
(tarball SHA-256 pinned and shipped as a release asset) plus
[`third_party/busybox-1.37.0/`](../third_party/busybox-1.37.0/README.md):
one patch, the exact `.config`, the applet link list, `LICENSE` and the build
scripts. See [BUILD.md](BUILD.md#busybox-complete-busybox-1370-official-zig-gpl-20).

## 2.x: stock 1.13.4 plus `busybox-extra`

2.x keeps the stock BusyBox 1.13.4 unchanged and ships the older,
narrower `payload/bin/busybox-extra` for the commands the stock one lacks.
The stock applet list and the `busybox-extra` rules in
`tools/ci/check_busybox_applets.py` stay on `main` for 2.x. They do not apply
to 3.0: on `next` the checker reads `applets.txt`, resolves simple variable
indirection, and treats `busybox-extra` as retired.
