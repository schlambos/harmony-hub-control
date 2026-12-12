# BusyBox 1.37.0 (`/bin/busybox` in 3.0's slim root)

The one BusyBox for Melodious 3.0. It replaces the stock Logitech BusyBox
1.13.4 **and** the old gap-filling `busybox-extra`: 3.0 has a single
`/bin/busybox` in the Layout R slim root (mtd3), with every applet link at
the stock location. PID 1's stock `rcS`/`inittab`/`udhcpc` scripts and every
Melodious script use it.

BusyBox is licensed under the GNU General Public License, version 2 only
([LICENSE](LICENSE), copied unchanged from the release tarball).

## Corresponding source

`busybox` (the binary in this directory) is built from exactly these, and
nothing else:

| Part | Where |
| --- | --- |
| Upstream source | `https://busybox.net/downloads/busybox-1.37.0.tar.bz2`, SHA-256 `3311dff32e746499f4df0d5df04d7eb396382d7e108bb9250e7b519b837043a4` (matches busybox.net's `.sha256`) |
| Our changes | [`patches/`](patches): one patch, `0001-libbb-xpipe-only-a-negative-result-is-failure.patch` |
| Configuration | [`busybox.config`](busybox.config), the complete `.config` (135 applets) |
| Applet links | [`applets.txt`](applets.txt), generated from the built binary with `make install CONFIG_PREFIX=...`; the slim-root builder installs every missing link at its stock location |
| Build scripts | the busybox section of `build/build_harmony_tools_kali.sh`, with `build/busybox-zig-cc.sh`, `build/busybox-zig-ar.sh` and `build/discard-mips-pdr.ld` |
| Compiler | the official Zig 0.16.0 (clang/LLD 21.1.0, musl), pinned by executable SHA-256 in the build script |

If you received the binary without the source, the files above are in this
repository at the same commit as the binary. Each Melodious release that ships
a 3.0 image also carries the upstream tarball, `busybox-1.37.0.tar.bz2`, as a
release asset (`tools/releases/release.py` checks it against the SHA-256
above). The BusyBox project publishes it at the address above too.

## The patch

Zig 0.16's libc returns the MIPS kernel's raw `pipe()` result: `fd[0]` on
success instead of 0, though both descriptors are right. BusyBox's `xpipe()`
treated anything non-zero as an error, so `tar z` and anything else built on
it died with "can't create pipe". The patch only treats a negative result as
a failure, which is all POSIX promises. `codex_webui.c` works around the same
quirk.

## Configuration

Built from the previous `busybox-extra` configuration, extended with the
stock 1.13.4 applets and every command the hub-side shell actually calls, then
resolved with `make oldconfig`. It is static MIPS32 big-endian, no debug,
with the shell and init the stock root expects:

- **Shell and system:** `ash` (also `sh`), `[[`, `[`, `test`, `init`,
  `linuxrc`, `getty`, `login`, `halt`, `poweroff`, `reboot`, `syslogd`,
  `klogd`, `logread`, `run-parts`, `setsid`.
- **Text, files and processes:** `awk`, `sed`, `grep`, `egrep`, `cut`, `tr`,
  `expr`, `basename`, `dirname`, `cat`, `echo`, `printf`, `ls` (including
  `-l`, `-t`, `-R`, `-F`, `--color`), `mkdir`, `rmdir`, `rm`, `mv`, `cp`,
  `ln`, `chmod`, `touch`, `mktemp`, `mkfifo`, `stat`, `sync`, `df`, `du`,
  `dd`, `find`, `xargs`, `cmp`, `diff`, `head`, `tail`, `wc`, `sort`,
  `uniq`, `seq`, `tee`, `timeout`, `usleep`, `sleep`, `watch`, `time`,
  `top`, `ps`, `pidof`, `pgrep`, `pkill`, `kill`, `killall`, `nice`,
  `renice`, `free`, `uptime`, `flock`, `fuser`, `lsof`, `nohup`, `env`,
  `yes`, `false`, `true`, `hexdump`, `od`, `strings`, `less`.
- **Hashes and archives:** `md5sum`, `sha256sum`, `gzip`, `gunzip`, `tar`,
  `unzip`.
- **Devices and filesystems:** `mount`, `umount`, `blkid`, `mkswap`,
  `swapon`, `swapoff`, `losetup`, `insmod`, `rmmod`, `lsmod`, `modprobe`.
- **Networking:** `ip` (`ip addr/link/route/rule/neigh`), `ifconfig`,
  `ifup`, `ifdown`, `route`, `udhcpc`, `arp`, `arping`, `ping`, `ping6`,
  `traceroute`, `nslookup`, `netstat`, `nc` (client), `wget`, `logger`,
  `sysctl`.
- **Editors:** `vi`.

`CONFIG_DESKTOP`, `CONFIG_LFS`, `CONFIG_STATIC`, `CONFIG_FEATURE_INSTALLER`
and `--help` text are on. `CONFIG_LONG_OPTS`, SUID, servers (`httpd`,
`telnetd`, `ftpd`, `tftpd`, `udhcpd`) and `mdev` stay off. `ash` has
`ASH_BASH_COMPAT` (`${var:0:1}`, `source`), `ASH_CMDCMD` (`command -v`,
`command`) and `ASH_MATH_SUPPORT`; `sha256sum -c` is enabled. Numeric and
string options of every built applet are at upstream's defaults. `nc` is the
client only (`NC_SERVER` and `NC_EXTRA` off: no `-l`, no `-e`).

To change the applets, edit `busybox.config` in a BusyBox 1.37.0 tree
(`make menuconfig` with the file as `.config`), copy the result back, rebuild
with `build/build_harmony_tools_kali.sh`, regenerate `applets.txt` with
`make install CONFIG_PREFIX=<dir>` over the same build, and update
`build/pins/busybox` and `tools/releases/release.py`'s README SHA check. The
build fails closed if `make oldconfig` would change the committed file.
Build with `SOURCE_DATE_EPOCH=1727395200 TZ=UTC` (the build script sets both)
so the header and the binary's banner match, and build twice to compare the
SHA-256 before repinning.

## 2.x

2.x keeps the stock BusyBox 1.13.4 and `payload/bin/busybox-extra`. The stock
1.13 applet list and rules are the ones in `main`'s
`tools/ci/check_busybox_applets.py`; this directory is 3.0's replacement.
