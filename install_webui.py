#!/usr/bin/env python3
"""
Linux/macOS installer for the Harmony Hub Control post-root web UI.

The hub must already have root SSH access. This installer intentionally uses
plain ssh plus remote "cat > file" uploads, because the minimal Dropbear setup
used by the root tool does not provide scp, sftp, or tftp.

Every candidate file is first uploaded into ONE private 0700 staging tree
under /var/volatile/codex-install-* (RAM), verified against locally computed
MD5 sums using strict BusyBox md5sum output, and compared with the hub's
current files. Candidates that already match are left alone.

RAM is measured, and the staging placement chosen, BEFORE anything is
uploaded (#453): only the files that actually change are sent, and when the
hub's free RAM cannot hold the staged files plus the rollback copies plus
the safety margin, they are staged on flash at /cache/codex-install-*
instead (or, when /cache cannot hold them either, installed in batches that
each fit, each with its own verified rollback). A hub that cannot hold even
one file anywhere is refused before anything is written, with the real
numbers.

The hub's BusyBox has no mktemp, stat, df, or sync applets, so everything
here uses only cat, cp, ln, mv, rm, chmod, mkdir, ls -l, awk, and md5sum.
Free flash is measured by payload/helpers/codex_flash_free, which runs from
the RAM staging tree and is never installed. The preflight compares it with
an estimate of what the changed files take on the hub's compressing jffs2 and
blocks (BLOCKED_CAPACITY) before writing anything when they don't fit.

Changed files normally install as a two-phase commit:

  1. copy each changed file next to its destination as <dest>.codex-new and
     verify it; if flash fills up anyway, every .codex-new is removed and no
     live file has changed (BLOCKED_CAPACITY);
  2. rename each .codex-new over its destination, codex_webui last.

When that peak (every new copy at once) does not fit the free flash, the
install switches to a sequential low-flash plan (#411): files are replaced
one at a time (write and verify <dest>.codex-new, rename it in, then the
next), so the peak is the largest single step, not the sum. The handoff
backup is kept in RAM during the install and saved to flash afterwards
only if space then allows. If even one file's new copy alone does not fit,
the planner frees that file's old copy first (its verified RAM rollback
copy already exists) and only then writes and renames the new one in:
the destination is briefly absent, never partial, and a power loss in
that window leaves the hub booting over SSH with that one file missing
until the installer is run again. When space is still short the planner
first prunes Melodious backup generations to the newest one of each kind
(the user is told, in the report and in removed_legacy lines).

When harmony-hub-root already left its dropbearmulti on the hub (either
build of our Dropbear: DROPBEAR_BUILDS), phase 1
hard-links it instead of writing a second copy.

Dead legacy data is removed automatically before the capacity check, with
no flag and no prompt: harmony-hub-root's staging folders and (once SSH
runs the installed Dropbear) its spare Dropbear copy; binaries an earlier
Melodious release installed that this one no longer ships, identified by
the hub's own /data/codex/bin/MANIFEST.txt (exact path plus the MD5 it
records); Melodious backup generations beyond the newest BACKUP_KEEP per
kind under /data/codex/resource-backups and /data/codex-backups; and
temporary files an interrupted install left behind (<dest>.codex-new /
.codex-rb next to installer destinations, and incomplete handoff folders).
Only those positively identified paths are ever removed: user resources
(/data/resources), the Dropbear SSH is running on, stock firmware files,
and /pkg/moosehead (measured and reported only) are never touched.
--remove-root-tool-leftovers is still accepted, as a no-op alias.

Originals are copied into RAM before phase 1, so any later failure restores
them (copy to <dest>.codex-rb, then rename) with their observed modes.

Preflight-only mode reports the inventory, actions, RAM headroom, backup
generations, handoff estimate, and verdict with zero persistent mutations and
no service actions. Default mode is upgrade and preserves existing
configuration; --clean-install regenerates configuration.
"""

from __future__ import annotations

import argparse
import getpass
import hashlib
import json
import re
import secrets
import shlex
import socket
import subprocess
import sys
import time
import zlib
from pathlib import Path

try:
    import dropbear_source
except ImportError:  # a source checkout: the module is at the repository root
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    import dropbear_source


ROOT = Path(__file__).resolve().parent
PAYLOAD = ROOT / "payload"

def build_layout_r_slim_root(backup_dir: Path, release_root: Path | None = None) -> dict:
    """Build Layout R's slim root on this PC from the owner's own backup.

    The Layout R migration's Step 0b (triage T4): runs right after the flash
    backup in backup_dir is verified and before any hub flash write, so an
    unsupported mtd3.bin fails while the hub is still untouched. The slim
    root contains Logitech's binaries from that backup, so it is built here
    and never downloaded. Pure Python (the desktop app runs this file with
    its bundled CPython on Windows: no POSIX shell, no admin rights); the
    builder and its inputs ship inside the hub release zip this installer
    came from. Returns the builder's result dict; raises a plain error.
    """
    base = Path(release_root) if release_root is not None else ROOT
    builder_path = base / "build/kernel6-sprint1/tools/build_slim_root.py"
    mtd3 = Path(backup_dir) / "mtd3.bin"
    if not mtd3.is_file():
        raise FileNotFoundError(f"no verified hub backup at {mtd3}: back the hub up first")
    if not builder_path.is_file():
        raise FileNotFoundError(
            f"the slim-root builder is not in {base}: run this installer from the "
            "Melodious hub release files (the desktop app does this for you)")
    import importlib.util

    spec = importlib.util.spec_from_file_location("build_slim_root", builder_path)
    builder = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(builder)
    out = Path(backup_dir) / "layout-r-work" / "slim-root-extra.sqfs"
    return builder.build_slim_root(
        mtd3,
        base / "third_party/busybox-1.37.0/busybox",
        base / "third_party/busybox-1.37.0/applets.txt",
        base / "build/kernel6-sprint1/slim-root-files",
        out,
        busybox_pin_path=base / "build/pins/busybox",
    )


STAGE_PREFIX = "/var/volatile/codex-install-"
# #453: a 32 MB hub cannot hold the staged candidates and the rollback copies
# in RAM, and it stalls when /var/volatile fills. /cache is the stock mtd5
# jffs2 partition (the hub's own crash logs live there and Melodious already
# writes /cache/bin); it is not the install's /data flash budget. When RAM is
# short the candidates and the rollback copies are staged there instead, in
# one private 0700 folder that is removed when the install ends.
CACHE_PATH = "/cache"
CACHE_STAGE_PREFIX = "/cache/codex-install-"
# #460: stock's software update writes into /cache too. A firmware download
# starts with system.clearCache() (it deletes everything in /cache) and then
# writes /cache/tempOta, /cache/tempOta<version>.zip and, at install time,
# /cache/ota-update.zip. Staging over one of those would delete a download in
# progress, and a download starting would delete the staging tree. An OTA
# artifact already there means /cache is not ours to use. Stock clears /cache
# before it downloads, so the free space to leave is not a firmware image;
# keep CACHE_MIN_FREE_BYTES spare for its crash logs and normal writes.
# /cache/factoryreset stays on the list: stock hal creates it (empty) on
# sys.factoryreset "1"/"all", and the initramfs at the next boot erases
# mtd:data and mtd:cache while it is there (unless an ota-update.zip boot
# intervenes) -- staging in /cache would be erased under the install.
# The trailing `:` pins the exit to 0 when nothing is found (the loop's last
# test would otherwise exit 1 and read as "didn't answer"); the leading test
# keeps a missing/unsearchable /cache a genuine non-zero.
CACHE_OTA_PROBE = (
    '[ -d /cache ] && [ -x /cache ] || exit 1; '
    'for p in /cache/tempOta /cache/tempOta*.zip /cache/ota-update.zip '
    '/cache/ota-update-complete.zip /cache/factoryreset; do '
    '[ -e "$p" ] && echo "ota=$p"; done; :'
)
# Linux 6.18 / Layout R (mtd5 named "store", no "cache" MTD) has no dedicated
# /cache flash partition: 6.18 mounts /cache on tmpfs (RAM) or /data.
CACHE_MTD_PROBE = (
    'if [ -r /proc/mtd ] && grep -q \'"store"\' /proc/mtd 2>/dev/null && '
    '! grep -q \'"cache"\' /proc/mtd 2>/dev/null; then echo layout_r; fi'
)
CACHE_MIN_FREE_BYTES = 1024 * 1024
# A /cache stage costs no RAM, but the install still runs shells, cp, mv and
# md5sum on the hub while the engine stays resident: this much usable RAM
# must be left, or /cache is not an option either (rc4 hub-VM gate). Same
# floor as desktop/src/hub-update.js and hub_update.sh.
CACHE_STAGE_RAM_FLOOR_BYTES = 1024 * 1024
HANDOFF_ROOT = "/data/codex-backups"
HANDOFF_BUDGET_BYTES = 256 * 1024
HANDOFF_KEEP = 3
WEBUI_DEST = "/data/codex/bin/codex_webui"
NEW_SUFFIX = ".codex-new"
RESTORE_SUFFIX = ".codex-rb"
# RAM that must stay free after staging and rollback copies (tmpfs is RAM).
RAM_MARGIN_BYTES = 4 * 1048576

# Free-space probe, run from the RAM staging tree only.
FLASH_HELPER = PAYLOAD / "helpers" / "codex_flash_free"
FLASH_HELPER_NAME = "codex_flash_free"
FLASH_PATH = "/data"
# jffs2 stores a file as zlib-compressed nodes of at most one 4 KiB page, each
# with a 68-byte header; its directory entry adds 40 bytes plus the name.
JFFS2_PAGE = 4096
JFFS2_NODE_HEADER = 68
JFFS2_DIRENT_HEADER = 40
# Flash kept spare on top of the estimate (#452). The free figure the hub
# reports counts space jffs2 will not give to a write: once fewer than its
# reserved erase blocks are free, a write is refused as soon as the dirty
# space left to reclaim drops under one erase block plus 1% of the partition
# (117,964 bytes on the hub's 5 MiB /data with 64 KiB blocks). Measured on a
# real hub: with 106,496 bytes still reported free not even a 2-byte file
# could be written, and codexactivity.lua (139,568 estimated, about 145,000
# real) needed 262,144 reported free to be written beside itself. So keep
# 128 KiB the hub reports but cannot write, plus 10% for the estimate itself
# (codex_webui took 954,368 bytes against 884,364 estimated).
FLASH_MARGIN_BYTES = 128 * 1024
FLASH_MARGIN_PERCENT = 10
# Free flash reads low for a few seconds after files are removed (erase
# blocks waiting to be erased are not counted yet). Before a step gives up
# on writing the new copy beside the old one, it re-reads up to this many
# times, this far apart, while the figure is still rising.
FLASH_SETTLE_READS = 3
FLASH_SETTLE_SECONDS = 2.0
NO_SPACE_TEXT = "No space left on device"
# A rollback restore that runs out of flash removes the new copy first and
# tries again this many times (a pause for the erase blocks in between).
RESTORE_ATTEMPTS = 3


def restore_order(done_items: list[dict[str, object]]) -> list[dict[str, object]]:
    """The order a rollback restores files in: reverse install order, then the
    files whose restore gives back the most flash first (flash_delta: the new
    copy's flash minus the original's; a stable sort keeps reverse install
    order among equals). The space a restore frees is there before a file
    whose original is bigger than its replacement needs it."""
    return sorted(reversed(done_items), key=lambda item: -int(item.get("flash_delta", 0)))

# USB Ethernet driver modules (usb_eth_service.sh loads them from here).
USB_NET_MODULES_DIR = "/data/codex/modules/usb-net/"

# What harmony-hub-root leaves behind. Its dropbearmulti is our Dropbear
# (DROPBEAR_BUILDS), and its staging folders hold about 0.5 MB of base64
# chunks each.
DROPBEAR_DEST = "/data/codex/bin/dropbearmulti"
# The pinned build's MD5 (the SHA-256 and size are in dropbear_source.py):
# enough to plan the install and compare with the hub without downloading it.
DROPBEAR_PIN_MD5 = "ceabc15471be6f67f1e13fccd20a9508"
ROOT_TOOL_DROPBEAR = "/data/rootssh/bin/dropbearmulti"
ROOT_TOOL_FILES = ["/data/rootssh/bin/dropbearmulti", "/data/rootssh/bin/dropbear", "/data/rootssh/bin/dropbearkey"]
ROOT_TOOL_STAGE_RE = re.compile(r"^/data/codexssh_[A-Za-z0-9_]+_stage$")
# Known builds of Dropbear, by MD5: their version. For 2025.89 that is the
# build build/build_harmony_tools_kali.sh makes, with the unloaded MIPS .pdr
# section stripped (as tools/hub-root ships it), and the same build with only
# a plain strip, which earlier releases and harmony-hub-root ship and older
# hubs run. Builds of one version load the same image, so
# either counts as the installed Dropbear and the root tool's copy is reused
# whichever it is. A new Dropbear release gets its own version here, so it
# still replaces the old one.
DROPBEAR_BUILDS = {
    "3733327fd04bca282dbf06f33da0bf6c": "2025.89",  # plain strip (older), 577296 bytes
    "ceabc15471be6f67f1e13fccd20a9508": "2025.89",  # .pdr stripped (current), 535652 bytes
}
# Files a process has open right now: the program a process runs
# (/proc/<pid>/exe) and the script a shell is reading (/proc/<pid>/fd). Replacing
# such a file does not give its old copy's flash back until that process stops:
# jffs2 keeps the nodes of an open file after the rename, so the old and the new
# copy share the flash until the services restart (rc4 hub-VM gate: three
# replaced programs held 324 KB the preflight had counted as freed, and the
# install ran out of flash at its last file). Read-only; the trailing `:` pins
# the exit to 0. A target that is not a path (socket:[n], pipe:[n]) is ignored
# by the reader.
HELD_OPEN_SCAN = (
    'for e in /proc/[0-9]*/exe /proc/[0-9]*/fd/*; do ls -l "$e" 2>/dev/null; done | '
    "awk '{ n = index($0, \" -> \"); if (n) print \"held_open path=\" substr($0, n + 4) }'; :"
)
HELD_OPEN_LINE_RE = re.compile(r"^held_open path=(/\S*)$")
# The hub's ls has no -R; a root-tool stage holds files and a chunks/ folder.
# Read-only; its VALUE is the parsed stdout, so the trailing `:` pins the exit
# to 0 (as BIN_DIR_SCAN) instead of resting on loop-exit semantics.
ROOT_TOOL_SCAN = (
    'for d in /data/codexssh_*_stage; do [ -d "$d" ] || continue; '
    "set -- $(ls -l \"$d\" \"$d/chunks\" 2>/dev/null | awk '/^-/ {s += $5; n++} END {print s + 0, n + 0}'); "
    'echo "root_tool_stage bytes=$1 files=$2 path=$d"; done; '
    "for f in /data/rootssh/bin/dropbearmulti /data/codex/bin/dropbearmulti; do "
    '[ -f "$f" ] && [ ! -L "$f" ] || continue; set -- $(ls -il "$f"); '
    'echo "dropbear_copy inode=$1 links=$3 path=$f"; done; :'
)
# Logitech's runtime for the Harmony Hub Extender (Zigbee/Z-Wave), installed
# once an Extender has been connected: about 5 MB. Only measured and reported:
# removing it breaks the Extender, so the installer never does.
EXTENDER_PACKAGE = "/pkg/moosehead"
# No du, find or ls -R on the hub: walk the folders, never through a symlink.
EXTENDER_SCAN = (
    'd=/pkg/moosehead; if [ -d "$d" ] && [ ! -L "$d" ]; then set -- "$d"; '
    'while [ $# -gt 0 ]; do d=$1; shift; ls -la "$d" 2>/dev/null; '
    'for e in "$d"/* "$d"/.[!.]*; do [ -d "$e" ] && [ ! -L "$e" ] && set -- "$@" "$e"; done; done | '
    "awk '/^-/ {s += $5; n++} END "
    '{print "extender_package bytes=" (s + 0) " files=" (n + 0) " path=/pkg/moosehead"}\'; fi'
)
# Removes the root tool's Dropbear only while SSH runs ours.
ROOT_TOOL_DROPBEAR_REMOVE = (
    "if [ -x /data/codex/bin/dropbear ] && grep /data/codex/bin/dropbear /usr/sbin/dropbear >/dev/null; then "
    "rm -f " + " ".join(ROOT_TOOL_FILES) + " && echo removed; fi"
)

# What Harmony-NG (iranl/harmony-ng) can leave on a hub, from its own
# sources (v3.1.2, tools/root_hub_usb.py BOOTSTRAP_SCRIPT_TEMPLATE,
# build/deploy_hub.py, payload/scripts/{init.sh,rcS.local,factory_reset.sh},
# tools/restore_stock.py). Its USB root tool, which restore_stock.py also runs
# unless --pure-stock is given, links /usr/sbin/dropbearkey and /usr/sbin/scp
# to /data/dropbearmulti and writes /usr/sbin/dropbear as a wrapper that runs
# it with -s -g; its installer links the same names to
# /data/harmony/bin/dropbearmulti. A link at /usr/sbin/dropbearkey blocks
# this installer, which never writes through a symlink (probe_destinations).
# Only that one is removed, after a backup: nothing starts it, and phase 1
# writes our wrapper there. Everything else is reported and left alone.
HARMONY_NG_LINKS = ["/usr/sbin/dropbear", "/usr/sbin/dropbearkey", "/usr/sbin/scp", "/usr/sbin/dropbearmulti"]
HARMONY_NG_REMOVABLE_LINKS = {"/usr/sbin/dropbearkey"}
HARMONY_NG_FILES = ["/data/dropbearmulti", "/etc/nowatchdog", "/etc/profile.d/00-harmony.sh", "/etc/dropbear/authorized_keys"]
HARMONY_NG_DIRS = ["/data/harmony", "/data/harmony-backups", "/data/stock_backup", "/data/preserved_config"]
# The stock programs Harmony-NG switches off with chmod -x while it runs, and
# its revert switches back on. Melodious needs Logitech's own software.
HARMONY_NG_STOCK_PROGRAMS = ["/opt/luaworks/luaworks", "/usr/bin/hal", "/usr/bin/dbus-daemon", "/usr/sbin/bluetoothd", "/usr/bin/watchdog"]
HARMONY_NG_CHMOD_FIX = "chmod +x " + " ".join(HARMONY_NG_STOCK_PROGRAMS)
HARMONY_NG_BACKUP_PREFIX = HANDOFF_ROOT + "/harmony-ng-"
HARMONY_NG_LINK_TARGET_RE = re.compile(r"^[A-Za-z0-9._/+-]+$")
# Read-only; no readlink or stat on the hub, so a link's target comes from ls -l.
HARMONY_NG_SCAN = (
    "for p in " + " ".join(HARMONY_NG_LINKS) + "; do "
    'if [ -L "$p" ]; then t=$(ls -l "$p" | sed \'s/.* -> //\'); echo "ng_link path=$p target=$t"; fi; done; '
    "for p in " + " ".join(HARMONY_NG_FILES) + "; do "
    '[ -f "$p" ] && [ ! -L "$p" ] && echo "ng_file path=$p"; done; '
    "for p in " + " ".join(HARMONY_NG_DIRS) + "; do "
    '[ -d "$p" ] && [ ! -L "$p" ] && echo "ng_dir path=$p"; done; '
    "for p in " + " ".join(HARMONY_NG_STOCK_PROGRAMS) + "; do "
    '[ -f "$p" ] && [ ! -x "$p" ] && echo "ng_noexec path=$p"; done; '
    "[ -f /usr/sbin/dropbear ] && [ ! -L /usr/sbin/dropbear ] && "
    # No grep -E on the stock BusyBox (invalid option there): two plain greps.
    "(grep '/data/dropbearmulti' /usr/sbin/dropbear >/dev/null 2>&1 || grep '/data/harmony/' /usr/sbin/dropbear >/dev/null 2>&1) && echo 'ng_wrapper path=/usr/sbin/dropbear'; "
    "[ -x /data/harmony/init.sh ] && grep /data/harmony/ /etc/init.d/rcS.local >/dev/null 2>&1 && echo 'ng_running path=/etc/init.d/rcS.local'; "
    "grep '^root::' /etc/passwd >/dev/null 2>&1 && echo 'ng_blank_password path=/etc/passwd'; :"
)


def harmony_ng_remove_command(links: dict[str, str]) -> str:
    """Back up the given Harmony-NG links (what ls -l shows, and a script that
    puts them back), then remove them. A link is only removed once its backup
    is written; anything still there afterwards is reported as kept=."""
    paths = " ".join(remote_quote(p) for p in sorted(links))
    restore = ["#!/bin/sh", "# Puts back the Harmony-NG links install_webui.py removed."]
    # Temp name + rename, never ln -sf: -sf unlinks the destination first,
    # so a full flash would destroy the working link (one is /usr/sbin/dropbear).
    restore += [
        f"rm -f {remote_quote(p + '.codex-new-link')}; "
        f"ln -s {remote_quote(links[p])} {remote_quote(p + '.codex-new-link')} && "
        f"mv -f {remote_quote(p + '.codex-new-link')} {remote_quote(p)}"
        for p in sorted(links)
    ]
    restore_args = " ".join(remote_quote(line) for line in restore)
    return (
        f'B={HARMONY_NG_BACKUP_PREFIX}$(date +%Y%m%d-%H%M%S); '
        f'mkdir -p "$B" && ls -l {paths} > "$B/links.txt" && '
        f'printf \'%s\\n\' {restore_args} > "$B/restore.sh" && chmod 755 "$B/restore.sh" && '
        f'for p in {paths}; do [ -L "$p" ] && rm -f "$p"; done; '
        f'[ -s "$B/links.txt" ] && echo "backup=$B"; '
        f'for p in {paths}; do if [ -L "$p" ] || [ -e "$p" ]; then echo "kept=$p"; fi; done; :'
    )

# Melodious backup generations kept per kind (resource, settings, handoff);
# older ones are dead weight the installer removes on its own. The handoff
# this install creates is added after cleanup and kept by prune_handoffs().
BACKUP_KEEP = 3
# Low-flash installs (#411) prune backups to the newest generation only,
# and only when the sequential plan still does not fit without it.
LOW_FLASH_KEEP = 1
RESOURCE_BACKUP_ROOT = "/data/codex/resource-backups"
REPAIR_REMOTE_MAPS_FLAG = "/data/codex/repair_remote_maps"
BACKUP_ROOTS = [RESOURCE_BACKUP_ROOT, HANDOFF_ROOT, "/data/codex/update-backups"]
# Names directly in /data/codex/bin the installer manages besides the
# manifest binaries: the Dropbear links phase wiring creates, the hal copies
# only an explicit setting installs, and the manifest itself. Anything else
# there is stale only when the hub's own MANIFEST.txt (left by an earlier
# Melodious install) records it with the MD5 the file still has.
MANAGED_BIN_FILES = {"dropbear", "dropbearkey", "dropbearmulti", "hal_multiremote", "hal_remotes", "MANIFEST.txt",
                     # No longer shipped (the first-party plugins replaced them) but never swept as
                     # dead data: bundled_plugins.sh removes each once its plugin has taken over, and
                     # not before, so an unconverted hub leaves the TV controlled as it was.
                     "codex_webos", "codex_androidtv"}
BIN_DIR = "/data/codex/bin"
# Read-only scan; its VALUE is the parsed stdout, not its exit code. On a freshly
# erased hub /data/codex/bin is empty, so the `for` glob stays literal and its
# final `[ -f ]` test is false, making the whole command exit 1. run_remote()
# treats any non-zero exit as fatal, so the trailing `:` pins the remote exit to
# 0. A real SSH/transport failure still surfaces (the ssh client returns 255
# before the remote `:` ever runs).
BIN_DIR_SCAN = (
    "ls -l /data/codex/bin 2>/dev/null | awk '/^-/ {print \"bin_file bytes=\"$5\" name=\"$NF}'; "
    "awk '$1 ~ /^[0-9a-f][0-9a-f][0-9a-f][0-9a-f]/ && length($1) == 32 "
    "{print \"old_manifest md5=\"$1\" name=\"$2}' /data/codex/bin/MANIFEST.txt 2>/dev/null; "
    "for f in /data/codex/bin/*; do [ -f \"$f\" ] && [ ! -L \"$f\" ] && md5sum \"$f\"; done; :"
)
# Every regular file under the backup roots, one line each; the installer
# aggregates them into generations and prunes past BACKUP_KEEP. The walk
# never follows a symlink (same shape as EXTENDER_SCAN). Trailing `:` pins
# the exit to 0 as BIN_DIR_SCAN: the value is stdout, not the exit code.
BACKUP_SCAN = (
    "for r in /data/codex/resource-backups /data/codex-backups /data/codex/update-backups; do "
    '[ -d "$r" ] && [ ! -L "$r" ] || continue; set -- "$r"; '
    'while [ $# -gt 0 ]; do d=$1; shift; '
    'for e in "$d"/* "$d"/.[!.]*; do '
    'if [ -d "$e" ] && [ ! -L "$e" ]; then set -- "$@" "$e"; '
    'elif [ -f "$e" ]; then sz=$(ls -l "$e" | awk \'{print $5}\'); '
    'echo "backup_file bytes=$sz path=$e"; fi; done; done; done; :'
)
HANDOFF_DIR_RE = re.compile(rf"^{re.escape(HANDOFF_ROOT)}/webui-handoff-\d{{8}}-\d{{6}}$")
INCOMPLETE_HANDOFF_RE = re.compile(rf"^{re.escape(HANDOFF_ROOT)}/\.incomplete-webui-handoff-\d{{8}}-\d{{6}}$")
RESOURCE_GEN_RE = re.compile(r"^\d{8}_\d{6}$")
SETTINGS_GEN_RE = re.compile(r"^settings_\d{8}_\d{6}$")
UPDATE_GEN_RE = re.compile(r"^\d+$")
# Paths cleanup must never remove, whatever the scans say: user resources,
# the Extender package (#118: detect and warn only), and stock firmware
# trees. Removal of anything outside the positively identified cleanup
# classes is refused by assert_removable().
NEVER_REMOVE_PREFIXES = ("/data/resources", EXTENDER_PACKAGE, "/usr", "/opt", "/etc", "/pkg", "/cache", "/home")


def assert_removable(path: str, kind: str, temp_files: list[str] | tuple[str, ...] = ()) -> None:
    """Fail closed: only the positively identified dead-data classes go.

    temp_files: the exact <dest>.codex-new/.codex-rb names this run probed and
    found to be regular files. Only those may go from under a protected
    prefix; the suffix alone proves nothing.
    """
    if kind == "install_temp" and path in temp_files:
        return
    if any(path == p or path.startswith(p + "/") for p in NEVER_REMOVE_PREFIXES):
        raise RuntimeError(f"refusing to remove protected path {path!r}")
    ok = (
        (kind == "root_tool_stage" and bool(ROOT_TOOL_STAGE_RE.match(path)))
        or (kind == "root_tool_dropbear" and path in ROOT_TOOL_FILES)
        or (kind == "stale_binary" and path.startswith(BIN_DIR + "/") and "/" not in path[len(BIN_DIR) + 1:])
        or (kind == "old_backup" and bool(HANDOFF_DIR_RE.match(path)))
        or (kind == "old_backup" and path.startswith(RESOURCE_BACKUP_ROOT + "/")
            and bool(RESOURCE_GEN_RE.match(path.rsplit("/", 1)[-1]) or SETTINGS_GEN_RE.match(path.rsplit("/", 1)[-1])))
        or (kind == "install_temp" and bool(INCOMPLETE_HANDOFF_RE.match(path)))
    )
    if not ok:
        raise RuntimeError(f"refusing to remove unclassified path {path!r} as {kind}")


# clear_temp_command's exit status when the name is taken by something else.
TEMP_NAME_TAKEN = 3


def clear_temp_command(path: str) -> str:
    """Clear a temporary name (<dest>.codex-new/.codex-rb) before it is written.

    cp overwrites a leftover rm could not remove, which can be a hard link to
    the running Dropbear, and replaces or follows a link. So only a regular
    file is removed, anything else is left as it is, and either way a name
    that is not clear stops the `&& cp` that comes next.
    """
    q = remote_quote(path)
    return (
        f"if [ -L {q} ] || {{ [ -e {q} ] && [ ! -f {q} ]; }}; then "
        f"echo {q} is not a regular file, left as it is >&2; exit {TEMP_NAME_TAKEN}; fi; rm -f {q}"
    )


def hub_copy_current(dest: str, have: str, want: str) -> bool:
    """True when a file with MD5 `have` on the hub can stand for ours (`want`)
    at `dest`: the same bytes, or at the Dropbear destination, another build
    of the same Dropbear version (DROPBEAR_BUILDS)."""
    if have == want:
        return True
    version = DROPBEAR_BUILDS.get(have)
    return dest == DROPBEAR_DEST and version is not None and version == DROPBEAR_BUILDS.get(want)

# Multiple remotes of one model (docs/MULTI_REMOTE.md). Stock hal keeps one
# remote per model: it unpairs an older one after every pair, and its key
# threads keep per-model state (one radio subscriber, one thread handle), so
# two remotes of one model hang its radio dispatcher. --multi-remote on makes a
# copy of the hub's own /usr/bin/hal with those made per slot and the
# same-model unpair kept only for remotes with a screen and the keyboard
# (whose thread state is per model too); rcS.local bind-mounts
# it over /usr/bin/hal at boot. The copy is built here from the hub's file
# with the edits in payload/helpers/hal_multiremote_patch.json; hal itself is
# never shipped.
HAL_PATH = "/usr/bin/hal"
HAL_MULTI_DEST = "/data/codex/bin/hal_multiremote"
MULTI_REMOTE_CONF = "/data/codex/multi_remote.conf"
# 1: /usr/sbin/dropbear (payload/scripts/dropbear) starts Dropbear with -s -g,
# key logins only. Absent or 0: password logins work too (the default, so a
# lost key isn't a lockout). Only --ssh-key-only writes it; upgrades keep it.
SSH_KEY_ONLY_CONF = "/data/codex/ssh_key_only.conf"
HAL_PATCH_FILE = PAYLOAD / "helpers" / "hal_multiremote_patch.json"
# Turning it off reboots into the stock hal, which hangs its radio on two
# remotes of one model. So --multi-remote off first checks the slot table on
# the hub, while the multi-remote hal runs: it writes the pending-restart guard
# (codex_webui's /api/remote-pair refuses while it's there; it lives in RAM
# and lapses after 10 minutes), refuses during an open pairing window, then
# reads rf.info. The copy itself is left to rcS.local, which deletes it at the
# next boot when the setting isn't 1.
MULTI_REMOTE_PENDING = "/var/run/codex-multi-remote-pending"
NO_SCREEN_EQUADS = ("16414", "16422", "16423")


def hal_bound_command() -> str:
    """Whether rcS.local bind-mounted the multi-remote copy over /usr/bin/hal at boot."""
    # The two-screen copy mounts there too: its gates say whether it carries multi-remote.
    return (
        f"if grep ' {HAL_PATH} ' /proc/mounts >/dev/null 2>&1 && ! grep '^.0' {HAL_GATES} >/dev/null 2>&1; "
        "then echo bound; else echo stock; fi"
    )


def multi_remote_off_check_command(guard: bool) -> str:
    # A guard that can't be written stops the check (guard-failed): without
    # it, nothing blocks a pair between the check and the reboot.
    touch = f"elif ! touch {MULTI_REMOTE_PENDING}; then echo guard-failed; " if guard else ""
    return (
        f"if ! grep ' {HAL_PATH} ' /proc/mounts >/dev/null 2>&1 || grep '^.0' {HAL_GATES} >/dev/null 2>&1; "
        "then echo inactive; "
        f"{touch}elif ps | grep '[r]f.pairing' >/dev/null 2>&1; then echo pairing; "
        "else /data/codex/bin/codex_hal_ltcp rf.info '{}' 8 2>&1; fi"
    )


def rf_duplicate_models(reply: str) -> str | None:
    """Models without a screen paired more than once in hal's rf.info answer,
    as "16414 (slots 1, 2)"; "" when none; None when it isn't a valid answer."""
    start = reply.find("{")
    try:
        doc = json.loads(reply[start:]) if start >= 0 else None
    except ValueError:
        doc = None
    if not isinstance(doc, dict) or doc.get("code") != 200 or not isinstance(doc.get("data"), dict):
        return None
    slots: dict[str, list[str]] = {}
    for dev in doc["data"].get("Devices") or []:
        if isinstance(dev, dict) and str(dev.get("EquadID")) in NO_SCREEN_EQUADS:
            slots.setdefault(str(dev["EquadID"]), []).append(str(dev.get("DeviceIndex", "?")))
    return "; ".join(f"{m} (slots {', '.join(v)})" for m, v in slots.items() if len(v) > 1)


def load_hal_patch(path: Path = HAL_PATCH_FILE) -> tuple[str, str, list[tuple[int, bytes, bytes]]]:
    """(stock md5, patched md5, [(offset, stock bytes, patched bytes)])."""
    doc = json.loads(path.read_text(encoding="utf-8"))
    edits = [(int(e["offset"], 16), bytes.fromhex(e["stock"]), bytes.fromhex(e["patched"])) for e in doc["edits"]]
    return doc["stock_md5"], doc["patched_md5"], edits


HAL_STOCK_MD5, HAL_MULTI_MD5, HAL_MULTI_PATCH = load_hal_patch()


def patched_hal(data: bytes) -> bytes:
    """The multi-remote hal from the hub's own /usr/bin/hal; fails closed."""
    digest = hashlib.md5(data).hexdigest()
    if digest == HAL_MULTI_MD5:
        return data  # already the patched build (read while it is bind-mounted)
    if digest != HAL_STOCK_MD5:
        raise RuntimeError(
            f"{HAL_PATH} on this hub is not the hal build multi-remote supports "
            f"(md5 {digest}, expected {HAL_STOCK_MD5} from firmware 4.15.600)"
        )
    out = bytearray(data)
    for offset, old, new in HAL_MULTI_PATCH:
        if bytes(out[offset : offset + len(old)]) != old:
            raise RuntimeError(f"{HAL_PATH}: unexpected bytes at {offset:#x}")
        out[offset : offset + len(new)] = new
    if hashlib.md5(out).hexdigest() != HAL_MULTI_MD5:
        raise RuntimeError("the patched hal does not match its expected md5")
    return bytes(out)


# Two remotes with a screen (docs/TWO_SCREEN_REMOTES.md). Stock hal has one
# HOT context (the link to remotes with a screen), so it unpairs an older
# screen remote after every pair, and two of them paired anyway share one set
# of sequence numbers. --two-screen on makes a second copy of the hub's own
# /usr/bin/hal that keeps HOT per radio slot; it carries the multi-remote
# changes too, and rcS.local binds it instead of the multi-remote copy while
# two_screen.conf asks for it. The copy is built here with the edits in
# payload/helpers/hal_remotes_patch.json (tools/build_hal_remotes.py writes
# that file from payload/source/hal_remotes).
HAL_REMOTES_DEST = "/data/codex/bin/hal_remotes"
TWO_SCREEN_CONF = "/data/codex/two_screen.conf"
# Boots in a row that bound the copy and didn't stay up four minutes (rcS.local).
HAL_REMOTES_TRIES = "/data/codex/hal_remotes.tries"
# What rcS.local told the copy at this boot: 1 or 0 for two-screen, multi-remote,
# serial, and a fourth 1 when USB Ethernet is on.
HAL_GATES = "/var/run/codex_hal_gates"
# USB Ethernet needs the copy too: it answers wifi.status for the cable while
# Wi-Fi is off (issue #705).
USB_ETH_CONF = "/data/codex/usb_eth.conf"
# Earlier copies that rcS.local still binds for two-screen (every byte they changed, this build writes too).
HAL_REMOTES_OLD_MD5 = "904560dfaa3dc84a175524c2a80ec240"
HAL_REMOTES_OLD_MD5S = (
    HAL_REMOTES_OLD_MD5,
    "b23827aa94da1240f1442bd4821be144",
    "a9105d66f3e7c683ce670541629b831c",
)
# Free flash the copy needs when only USB Ethernet asks for it: its size plus a margin.
HAL_REMOTES_FLASH_NEED = 363640 + 128 * 1024
HAL_REMOTES_PATCH_FILE = PAYLOAD / "helpers" / "hal_remotes_patch.json"
# --two-screen value -> two_screen.conf. "once" is cleared by rcS.local before
# it binds the copy, so the next boot of any kind is back on the stock hal;
# "serial" serves one remote's object at a time (the fallback mode).
TWO_SCREEN_SETTINGS = {"on": "1", "once": "once", "serial": "serial", "serial-once": "serial-once"}
# Custom NTP servers the hub's clock sync asks instead of the default public
# ones, one per line (netservicestarter.lua; System -> Custom NTP server in the
# web app). An empty file means the defaults again. Same rules as codex_webui.
NTP_SERVERS_CONF = "/data/codex/ntp_servers.conf"
NTP_SERVERS_MAX = 3
NTP_HOST_RE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9.-]{0,252}$")


def parse_ntp_servers(value: str) -> list[str]:
    """--ntp-server: hosts or IPv4 addresses split by commas or spaces; "" clears."""
    hosts = [h for h in re.split(r"[\s,]+", value.strip()) if h]
    if len(hosts) > NTP_SERVERS_MAX:
        raise RuntimeError(f"--ntp-server takes at most {NTP_SERVERS_MAX} NTP servers")
    for host in hosts:
        if not NTP_HOST_RE.match(host):
            raise RuntimeError(f"--ntp-server: {host!r} is not a host name or IPv4 address")
    return hosts


def load_hal_remotes_patch(path: Path = HAL_REMOTES_PATCH_FILE) -> tuple[str, list[tuple[int, bytes | None, bytes]]]:
    """(patched md5, [(offset, stock bytes or None, patched bytes)]). The one
    edit without stock bytes is the added code, laid over hal's unloaded .pdr
    section: the whole-file md5 vouches for what it replaces."""
    doc = json.loads(path.read_text(encoding="utf-8"))
    if doc["stock_md5"] != HAL_STOCK_MD5:
        raise RuntimeError(f"{path.name} is for another hal build")
    edits = [
        (int(e["offset"], 16), bytes.fromhex(e["stock"]) if "stock" in e else None, bytes.fromhex(e["patched"]))
        for e in doc["edits"]
    ]
    return doc["patched_md5"], edits


HAL_REMOTES_MD5, HAL_REMOTES_PATCH = load_hal_remotes_patch()


def running_hal_command() -> str:
    """The hal that runs (through the bind mount, if there is one), the gates
    rcS.local gave it, and whether multi-remote would be left without a copy."""
    return (
        f"md5sum {HAL_PATH} 2>/dev/null; echo gates=$(cat {HAL_GATES} 2>/dev/null); "
        f"echo multi=$(cat {MULTI_REMOTE_CONF} 2>/dev/null); "
        f"if [ -f {HAL_MULTI_DEST} ]; then echo multi_copy=yes; else echo multi_copy=no; fi"
    )


def hal_load_check_command() -> str:
    """Run the installed copy with an option hal doesn't have: it prints its
    usage and exits before it opens anything. That the hub's kernel and loader
    start the copy at all is the one thing no test off the hub can show."""
    # hal's usage text ends without a newline: put the exit status on its own line.
    return f"{HAL_REMOTES_DEST} -h 2>&1; rc=$?; echo; echo rc=$rc"


def remotes_hal(data: bytes) -> bytes:
    """The two-screen hal from the hub's own /usr/bin/hal; fails closed."""
    digest = hashlib.md5(data).hexdigest()
    if digest == HAL_REMOTES_MD5:
        return data  # already this build (read while it is bind-mounted)
    if digest == HAL_MULTI_MD5:
        # The multi-remote copy is bound: take its edits back out to get the stock file.
        out = bytearray(data)
        for offset, old, new in HAL_MULTI_PATCH:
            if bytes(out[offset : offset + len(new)]) != new:
                raise RuntimeError(f"{HAL_PATH}: unexpected bytes at {offset:#x}")
            out[offset : offset + len(old)] = old
        data = bytes(out)
        digest = hashlib.md5(data).hexdigest()
    older = digest in HAL_REMOTES_OLD_MD5S  # every byte it changed, this build writes too
    if digest != HAL_STOCK_MD5 and not older:
        raise RuntimeError(
            f"{HAL_PATH} on this hub is not the hal build two-screen supports "
            f"(md5 {digest}, expected {HAL_STOCK_MD5} from firmware 4.15.600). If another "
            "copy of hal is bound over it, restart the hub into the stock hal first."
        )
    out = bytearray(data)
    for offset, old, new in HAL_REMOTES_PATCH:
        if old is not None and not older and bytes(out[offset : offset + len(old)]) != old:
            raise RuntimeError(f"{HAL_PATH}: unexpected bytes at {offset:#x}")
        out[offset : offset + len(new)] = new
    if len(out) != len(data) or hashlib.md5(out).hexdigest() != HAL_REMOTES_MD5:
        raise RuntimeError("the two-screen hal does not match its expected md5")
    return bytes(out)


HANDOFF_REQUIRED_PATHS = [
    "/etc/init.d/rcS.local",
    "/opt/luaworks/tasks/connectserver/netservicestarter.lua",
    "/usr/sbin/dropbear",
    "/usr/sbin/dropbearkey",
    "/data/codex/hub_id",
    "/data/codex/cloud_blocker.conf",
    "/data/codex/offline_egress_guard.sh",
    "/data/codexmqtt/config.json",
    "/pkg/codexactivity/codexactivity.lua",
    "/pkg/codexactivity/manifest.json",
]

# codex_webui supervision stand-aside (payload/scripts/recovery_ap.sh):
# the recovery monitor restarts a dead web server, so an installer that
# stops it on purpose must say so first. The hold is a RAM file holding an
# expiry (uptime + 900 seconds): while it is there the monitor does
# nothing and counts no restart, so the old copy can never come back
# mid-update; the expiry means an installer that died mid-update does not
# disable supervision for good. Written before the first file an update
# can stop, again at the start of start_services (whose killall is the
# other stop), and removed once start_services has the new copy running.
# install_webui.ps1 and hub_update.sh write the same file the same way.
WEBUI_HOLD_PATH = "/var/run/codex-webui-hold"
WEBUI_HOLD_SET = (
    "awk '{ print int($1) + 900 }' /proc/uptime > /var/run/codex-webui-hold 2>/dev/null || "
    ": > /var/run/codex-webui-hold; "
)
WEBUI_HOLD_CLEAR = "rm -f /var/run/codex-webui-hold; "

# Remote shell snippets for start_services (also in install_webui.ps1).
# A guard from before the Wi-Fi watchdog traps TERM (to remove its pid file)
# and keeps looping, so it gets KILL if TERM didn't end it.
GUARD_REPLACE = (
    "gpid=$(cat /var/run/codex-offline-egress.pid 2>/dev/null); "
    "case \"$gpid\" in ''|*[!0-9]*) ;; *) kill \"$gpid\" 2>/dev/null; sleep 1; "
    "kill -0 \"$gpid\" 2>/dev/null && kill -9 \"$gpid\" 2>/dev/null; "
    # Only its own leftover: init.sh's loop may already have started the new
    # guard, which wrote its pid there.
    "[ \"$(cat /var/run/codex-offline-egress.pid 2>/dev/null)\" = \"$gpid\" ] && rm -f /var/run/codex-offline-egress.pid ;; esac; "
)
USB_ETH_RESTART = (
    "if [ -x /data/codex/usb_eth_service.sh ] && grep '^ENABLED=1$' /data/codex/usb_eth.conf >/dev/null 2>&1; then "
    "/data/codex/usb_eth_service.sh restart >/dev/null 2>&1 & fi; "
)
# What the setup doesn't use doesn't run (docs/ARCHITECTURE.md, "What runs while
# the hub is idle"): the Bluetooth text runtime is restarted only on a hub with
# a keyboard target, the same three files init.sh's bt_keyboard_configured
# reads. The network TV workers are plugin workers that plugin-service keeps.
BTHID_KEYBOARD_START = (
    "if [ -s /data/codex/bthid_target ] || [ -s /data/codex/bthid_profile ] || "
    "tr ',' '\\n' 2>/dev/null < /data/codex/bt-devices.json | grep bdaddr >/dev/null 2>&1; then "
    "/data/codex/bin/codex_bthid_keyboard >> /var/volatile/codex-init.log 2>&1 & fi; "
)

# Artifacts an upgrade must never replace unless explicitly supplied.
UPGRADE_PROTECTED_PATHS = [
    "/data/codex/hub_id",
    "/data/codex/cloud_blocker.conf",
    MULTI_REMOTE_CONF,
    TWO_SCREEN_CONF,
    SSH_KEY_ONLY_CONF,
    "/data/codexmqtt/config.json",
    "/data/codex/resource-backups",
    "/data/codex-backups",
    "/data/codex/update-backups",
]

VERDICT_ALLOWED = "ALLOWED"
VERDICT_CAPACITY = "BLOCKED_CAPACITY"
VERDICT_ROLLBACK_CAPACITY = "BLOCKED_ROLLBACK_CAPACITY"

# Appended when ssh answers "Permission denied": a hub rooted by another
# tool holds that tool's key in authorized_keys, not the harmony_owner_*
# default this installer looks for.
SSH_KEY_HINT = (
    "hint: the hub refused this SSH key. If the hub was rooted with a different tool (harmony-hub-root, harmony-ng), its authorized_keys holds that tool's key, not this one - pass it with --key-path (PowerShell: -KeyPath)."
)
VERDICT_CONFIG_UNCERTAIN = "BLOCKED_CONFIGURATION_UNCERTAINTY"
VERDICT_VALIDATION = "BLOCKED_VALIDATION_FAILURE"

# Plain-English explanations for known failures: what happened, and one
# concrete next step. The same wording is in desktop/src/plain-errors.js,
# desktop/src/wizard/flow.js and install_webui.ps1; the desktop plain
# errors test proves the copies agree. The technical verdict lines still
# follow for the log and for tooling that reads them.
PLAIN_ERRORS = [
    (
        "tde_gate",
        r"TDE gate|tdeenable|code=203|Firmware download in progress|stuck waiting on Logitech|harmony\.log\?put writer is not ready",
        "Your hub is stuck waiting on Logitech's servers and local setup did not finish in time.",
        "Nothing on the hub was changed. Wait a few minutes, then run setup again later. Keep the hub on its wall adapter while setup runs.",
    ),
    (
        "ram_short_staging",
        r"Not enough free RAM for the staged files|staged on /cache flash instead",
        "The hub does not have enough free memory to hold the whole update at once.",
        "The installer puts the files on the hub's /cache flash instead, which uses no hub memory, and removes them when it finishes. Keep the hub on its wall adapter.",
    ),
    (
        "batch_install",
        r"so the install runs in [0-9]+ batches|Sending batch [0-9]+ of [0-9]+|installed in smaller batches",
        "The hub cannot hold the whole update at once, so the installer sends it in smaller batches.",
        "Keep the hub on its wall adapter and this computer connected until every batch finishes.",
    ),
    (
        "cache_firmware_guard",
        r"Logitech firmware update is staged there|the /cache update check didn't answer|firmware-download guard",
        "Melodious did not use the hub's /cache space because a Logitech firmware update may be using it.",
        "Wait for any firmware update to finish, then restart the hub and run the installer again.",
    ),
    (
        "cache_space",
        r"only [0-9]+ bytes are free there|at least [0-9]+ (?:are left|stay) for the hub's own logs",
        "The hub's /cache space is too full for a safe update.",
        "Free space on /cache, then run the installer again. The hub keeps some /cache space for its own logs and firmware updates.",
    ),
    (
        "rollback_capacity",
        r"BLOCKED_ROLLBACK_CAPACITY|not enough free RAM|enough free memory for a safe update|rollback copies of the files|free RAM [^\n]*rollback copies \+ margin|this update needs [^\n]*bytes of RAM|can't hold this update|cannot hold the files|even one file at a time|alone needs [^\n]*bytes of RAM",
        "The hub does not have enough free memory or /cache space to hold even one of the update's files safely.",
        "Restart the hub to free memory, free space on /cache, then run the installer again. Nothing was changed.",
    ),
    (
        "capacity_flash",
        r"BLOCKED_CAPACITY|not enough free flash|insufficient free flash|even with older backup generations removed|short by [^\n]*bytes",
        "The hub does not have enough free space on flash for Melodious.",
        "Free flash space on the hub, then run the installer again. If you no longer use a Harmony Hub Extender, back up and remove its package too. Nothing was changed.",
    ),
    (
        "config_uncertain",
        r"BLOCKED_CONFIGURATION_UNCERTAINTY",
        "The hub has no clear Melodious setup to update, so the installer cannot tell what to keep.",
        "Pass the numeric Hub ID, or use a clean install, then run the installer again. Nothing was changed.",
    ),
    (
        "validation",
        r"BLOCKED_VALIDATION_FAILURE|Installer preflight blocked",
        "A safety check failed before anything was installed.",
        "Nothing was changed. Read the technical details in the log, fix the cause, then run the installer again.",
    ),
    (
        "webui_unreachable",
        r"did not become reachable|Web UI did not|unreachable on port 8080|did not answer[^\n]*8080|8080[^\n]*did not answer",
        "Melodious was installed, but the hub web app did not answer on port 8080 in time.",
        "Wait a minute for the hub to finish restarting on Wi-Fi, then open the web app, or run the installer again. Keep the hub on its wall adapter.",
    ),
    (
        "ssh_upload_dropped",
        r"link to the hub keeps dropping",
        "The connection to the hub kept dropping while files were being sent to it.",
        "Move the hub closer to the router or use a wired computer, then try again. Nothing changed on the hub.",
    ),
    (
        "ssh_ended",
        r"ssh exited with (null|\d+)|EPIPE|Broken pipe",
        "The connection to the hub over SSH ended before the update finished.",
        "Keep this computer and the hub on the same network and keep the hub plugged in, then try again. If it keeps happening, check the log and try the installer again.",
    ),
    (
        "host_key_changed",
        r"REMOTE HOST IDENTIFICATION|SSH host key changed|Host key verification failed",
        "The hub security key changed since the last connection.",
        "If you reset this hub yourself, trust the new key and try again. Otherwise, stop and check that you are connected to your own hub.",
    ),
    (
        "ssh_key_missing",
        r"SSH private key|no SSH key|SSH key (was )?not found",
        "This computer has no SSH key for signing in to your hub.",
        "Run the root step again so it creates the key in the .ssh folder on this computer, then try again.",
    ),
    (
        "ssh_key_refused",
        r"Permission denied",
        "The hub refused the SSH key.",
        "Use the SSH key that the installer created for this hub, then try again. The key is in the .ssh folder on this computer.",
    ),
    (
        "ssh_unreachable",
        r"couldn't reach the hub over SSH|could not resolve|No route to host|Connection refused",
        "The hub could not be reached over SSH on port 22.",
        "Make sure the hub is powered on and on the same network as this computer, then try again.",
    ),
    (
        "no_ssh_client",
        r"no ssh program|OpenSSH client|ENOENT|ssh\.exe",
        "This computer has no SSH program.",
        "Add the OpenSSH client, then try again. On Windows, add it in Settings under Optional features.",
    ),
    (
        "no_usb_hid",
        r"No Harmony Hub USB HID|No Harmony Hub[^\n]*USB",
        "This computer cannot see a Harmony Hub over USB.",
        "Use a USB cable that carries data, not a charge-only cable. Plug the hub straight into this computer, not through a monitor or a USB hub. Try another USB port. On Windows, try running the app as administrator.",
    ),
    (
        "invalid_ssid",
        r"Invalid Wi-Fi SSID|invalid_ssid",
        "The Wi-Fi network name is not valid.",
        "Enter the Wi-Fi network name exactly as it appears on the router, then try again.",
    ),
    (
        "hub_id",
        r"Invalid Hub ID|Hub ID is required|Hub ID[^\n]*(missing|not found|required)|no Hub ID|hub_id[^\n]*(missing|required|not found)",
        "The hub has no valid Hub ID, so Melodious cannot address it.",
        "Run the root tool again so it writes the Hub ID, or pass the numeric Hub ID that the root tool printed. Do not guess the Hub ID.",
    ),
    (
        "dropbear_download",
        r"Couldn't download the Dropbear|no Dropbear SSH server to download",
        "Melodious could not download the small SSH server the hub needs.",
        "Check this computer's internet connection, then try again. If it stays offline, choose a local dropbearmulti file instead.",
    ),
    (
        "dropbear_checksum",
        r"Dropbear SSH server[^\n]*SHA-256 mismatch|not the build Melodious ships",
        "The SSH server file Melodious received is not the build it expects, so it was not used.",
        "Download Melodious again from GitHub, or choose a local dropbearmulti file instead.",
    ),
    (
        "timeout",
        r"timed out|timeout|didn't finish the update in|did not finish in time",
        "The update took too long and was stopped.",
        "Keep the hub plugged in and this computer on the same network, then try again. The full log for this run is saved on this computer.",
    ),
]
PLAIN_ERROR_RES = [(key, re.compile(pattern, re.IGNORECASE), what, nxt) for key, pattern, what, nxt in PLAIN_ERRORS]
VERDICT_PLAIN_KEY = {
    VERDICT_CAPACITY: "capacity_flash",
    VERDICT_ROLLBACK_CAPACITY: "rollback_capacity",
    VERDICT_CONFIG_UNCERTAIN: "config_uncertain",
    VERDICT_VALIDATION: "validation",
}


def plain_error_for(text: str) -> tuple[str, str, str] | None:
    """The plain (key, what, next) entry for a raw error text, or None."""
    for key, pattern, what, nxt in PLAIN_ERROR_RES:
        if pattern.search(text or ""):
            return key, what, nxt
    return None


def plain_text_for_key(key: str) -> str:
    """The plain sentence and next step for a catalog key."""
    for entry_key, _pattern, what, nxt in PLAIN_ERROR_RES:
        if entry_key == key:
            return f"{what} {nxt}"
    raise KeyError(key)

MD5_LINE_RE = re.compile(r"^([0-9a-f]{32})  (.+)$")

TURN_OFF_SCRIPT_PATH = "/var/volatile/codex-turn-off.sh"
MELODIOUS_OFF_MARKER = "/etc/melodious-off"
LEGACY_MELODIOUS_OFF_MARKER = "/data/codex/melodious-off"
MELODIOUS_OFF_REFUSAL = "Melodious is turned off on this hub. Run with --turn-on to turn it back on first."
MELODIOUS_OFF_CHECK_CMD = (
    f"if [ -f {MELODIOUS_OFF_MARKER} ] || [ -f {LEGACY_MELODIOUS_OFF_MARKER} ]; then echo off; fi"
)
# EXPERIMENTAL turn-off/on disclaimer, printed as a banner before any action.
# install_webui.ps1 carries an identical copy ($ExperimentalTurnOffWarning;
# tools/installer_contract_smoke.py checks byte-for-byte parity).
EXPERIMENTAL_TURN_OFF_WARNING = (
    "EXPERIMENTAL: turning Melodious off/on has NOT been validated on live hardware.\n"
    "Whether the Harmony app fully reclaims the hub is unproven.\n"
    "Back up first (Web UI -> Download full backup). Proceed at your own risk."
)

GATE_SCRIPT_SPECS: list[tuple[str, str, str, Path]] = [
    ("/etc/init.d/rcS.local", "755", "runtime", PAYLOAD / "scripts" / "rcS.local"),
    (
        "/opt/luaworks/tasks/connectserver/netservicestarter.lua",
        "644",
        "runtime",
        PAYLOAD / "scripts" / "netservicestarter.lua",
    ),
    ("/data/codex/init.sh", "755", "runtime", PAYLOAD / "scripts" / "init.sh"),
    (
        "/data/codex/offline_egress_guard.sh",
        "755",
        "runtime",
        PAYLOAD / "scripts" / "offline_egress_guard.sh",
    ),
    ("/data/codex/usb_eth_service.sh", "755", "runtime", PAYLOAD / "scripts" / "usb_eth_service.sh"),
    ("/data/codex/usb_port_service.sh", "755", "runtime", PAYLOAD / "scripts" / "usb_port_service.sh"),
    ("/data/codex/ble_service.sh", "755", "runtime", PAYLOAD / "scripts" / "ble_service.sh"),
    ("/data/codex/hubd_service.sh", "755", "runtime", PAYLOAD / "scripts" / "hubd_service.sh"),
    ("/data/codex/bundled_plugins.sh", "755", "runtime", PAYLOAD / "scripts" / "bundled_plugins.sh"),
    ("/data/codex/recovery_ap.sh", "755", "runtime", PAYLOAD / "scripts" / "recovery_ap.sh"),
    ("/data/codex/codex_breadcrumb.sh", "755", "runtime", PAYLOAD / "scripts" / "codex_breadcrumb.sh"),
    ("/pkg/codexactivity/codexactivity.lua", "644", "plugin", PAYLOAD / "activity" / "codexactivity.lua"),
    ("/pkg/codexmqtt/codexmqtt.lua", "644", "plugin", PAYLOAD / "mqtt" / "codexmqtt.lua"),
    ("/pkg/haautomation/haautomation.lua", "644", "plugin", PAYLOAD / "haautomation" / "haautomation.lua"),
]

# Runs on the hub. install_webui.ps1 carries an identical copy
# (tools/installer_contract_smoke.py checks byte-for-byte parity).
TURN_OFF_SCRIPT = r"""#!/bin/sh
# Single-state Melodious off/on helper, run ON THE HUB by install_webui.py
# (--turn-off / --turn-on) and install_webui.ps1 (-TurnOff / -TurnOn).
#
# One marker file, /etc/melodious-off, gates rcS.local, netservicestarter.lua,
# init.sh, the *_service.sh wrappers, and the /pkg Lua plugins. No Melodious
# configs, plugins, or patched hal copies are moved or edited.
#
#   sh turn_off.sh check [--force]         preflight + current state for --turn-off
#   sh turn_off.sh apply [--force]         write /etc/melodious-off, restore WAN
#                                          route, reconnect Wi-Fi if suspended
#   sh turn_off.sh verify-off              post-reboot verification for --turn-off
#   sh turn_off.sh check-on                preflight + hal load-check for --turn-on
#   sh turn_off.sh apply-on                unlink /etc/melodious-off (+ legacy)
#   sh turn_off.sh verify-on <hal-kind>    post-reboot verification for --turn-on
#
# BusyBox 1.13 on the hub: no stat, mktemp, rmdir, head, tail, sort, df or grep -E.

set -u
R=${CODEX_OFF_ROOT:-}
PATH=${CODEX_OFF_PATH:-/data/codex/bin:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin}
export PATH

MARKER=/etc/melodious-off
LEGACY_MARKER=/data/codex/melodious-off
HOSTS=/etc/hosts
PROBE_MARK="# codex: Harmony Touch sync probe"
WPA_CONF=/etc/wpa_supplicant.conf
PREFS=/data/luaworks/provision/preferences
WIFI_OFF_STATE=/var/run/codex-usb-eth-wifi-off
MULTI_PENDING=/var/run/codex-multi-remote-pending
HAL_PATH=/usr/bin/hal
HAL_REMOTES=/data/codex/bin/hal_remotes
HAL_MULTI=/data/codex/bin/hal_multiremote
HAL_GATES=/var/run/codex_hal_gates
TWO_SCREEN_CONF=/data/codex/two_screen.conf
MULTI_REMOTE_CONF=/data/codex/multi_remote.conf
USB_ETH_CONF=/data/codex/usb_eth.conf
WIFI_WAIT=${CODEX_WIFI_WAIT:-15}

BOOTSTRAP_ALWAYS="/etc/init.d/rcS.local /opt/luaworks/tasks/connectserver/netservicestarter.lua"
BOOTSTRAP_IF_PRESENT="/data/codex/init.sh /data/codex/offline_egress_guard.sh /data/codex/usb_eth_service.sh /data/codex/usb_port_service.sh /data/codex/ble_service.sh /data/codex/hubd_service.sh /data/codex/bundled_plugins.sh /data/codex/recovery_ap.sh /data/codex/codex_breadcrumb.sh /pkg/codexactivity/codexactivity.lua /pkg/codexmqtt/codexmqtt.lua /pkg/haautomation/haautomation.lua"

die() { echo "error=$*"; exit 1; }

ps_out() {
  if [ -n "${CODEX_OFF_PS_FILE:-}" ]; then
    cat "$CODEX_OFF_PS_FILE" 2>/dev/null || true
  elif [ -n "$R" ]; then
    cat "$R/proc/codex_ps" 2>/dev/null || true
  else
    ps 2>/dev/null || true
  fi
}

pid_alive() {
  [ -f "$1" ] || return 1
  _p=$(sed -n '1p' "$1" 2>/dev/null)
  case "$_p" in *[!0-9]*|"") return 1 ;; esac
  if [ -n "$R" ]; then
    ps_out | awk -v p="$_p" '$1 == p { f = 1 } END { exit !f }'
  else
    kill -0 "$_p" 2>/dev/null
  fi
}

route_out() {
  if [ -n "$R" ] && [ -f "$R/proc/codex_route" ]; then
    cat "$R/proc/codex_route" 2>/dev/null || true
  else
    route -n 2>/dev/null || true
  fi
}

emit_boot_stamp() {
  _bid=$(sed -n '1p' "$R/proc/sys/kernel/random/boot_id" 2>/dev/null || true)
  _bt=$(awk '$1 == "btime" { print $2; exit }' "$R/proc/stat" 2>/dev/null || true)
  _up=$(awk '{ print int($1); exit }' "$R/proc/uptime" 2>/dev/null || true)
  echo "boot_id=$_bid"
  echo "btime=$_bt"
  echo "uptime_s=$_up"
}

wifi_ipv4() {
  ifconfig ath0 2>/dev/null | sed -n 's/.*inet addr:\([0-9.]*\).*/\1/p' | sed -n '1p'
}

wired_ipv4s() {
  {
    if [ -x "$R/data/codex/bin/codex_usbeth" ]; then
      "$R/data/codex/bin/codex_usbeth" status 2>/dev/null | sed -n 's/^ipv4=\([0-9.]*\)$/\1/p'
    fi
    ifconfig 2>/dev/null | awk '
      /^[A-Za-z0-9]/ { iface = $1 }
      iface != "" && iface != "lo" && iface != "ath0" && iface != "ath1" && /inet addr:/ {
        s = $0; sub(/^.*inet addr:/, "", s); sub(/[^0-9.].*$/, "", s)
        if (s != "") print s
      }'
  } | awk '!seen[$0]++'
}

wifi_off_active() {
  [ -f "$R$WIFI_OFF_STATE" ] && return 0
  if grep '^WIFI_OFF=1$' "$R$USB_ETH_CONF" >/dev/null 2>&1; then
    if wpa_cli -i ath0 status 2>/dev/null | grep '^wpa_state=DISCONNECTED$' >/dev/null 2>&1; then
      return 0
    fi
  fi
  return 1
}

emit_network_state() {
  if route_out | awk '$1 == "0.0.0.0" && $4 ~ /G/ { f = 1 } END { exit !f }'; then
    echo "internet_route=yes"
  else
    echo "internet_route=no"
  fi
  if wifi_off_active; then
    echo "wifi_off_active=yes"
  else
    echo "wifi_off_active=no"
  fi
  echo "wifi_ip=$(wifi_ipv4)"
  for _wip in $(wired_ipv4s); do
    echo "wired_ip=$_wip"
  done
}

check_bootstrap_targets() {
  _need=no
  for _p in $BOOTSTRAP_ALWAYS; do
    if [ ! -f "$R$_p" ] || ! grep -F "$MARKER" "$R$_p" >/dev/null 2>&1; then
      _need=yes
      echo "bootstrap_target=$_p"
    fi
  done
  for _p in $BOOTSTRAP_IF_PRESENT; do
    if [ -f "$R$_p" ] && ! grep -F "$MARKER" "$R$_p" >/dev/null 2>&1; then
      _need=yes
      echo "bootstrap_target=$_p"
    fi
  done
  echo "bootstrap_needed=$_need"
}

report_off() {
  emit_boot_stamp
  _reasons=""
  add_reason() { _reasons="${_reasons:+$_reasons, }$1"; }

  if [ -f "$R$MARKER" ]; then
    echo "marker=present"
  else
    echo "marker=absent"
    add_reason "marker=absent"
  fi
  if [ -f "$R$LEGACY_MARKER" ]; then
    echo "legacy_marker=present"
    add_reason "legacy_marker=present"
  else
    echo "legacy_marker=absent"
  fi

  _boot_out=$(check_bootstrap_targets)
  echo "$_boot_out"
  if echo "$_boot_out" | grep '^bootstrap_needed=yes$' >/dev/null 2>&1; then
    add_reason "bootstrap_needed=yes"
  fi

  _ps=$(ps_out)
  if echo "$_ps" | grep '[c]odex_webui' >/dev/null 2>&1; then
    echo "webui=running"
    add_reason "webui=running"
  else
    echo "webui=stopped"
  fi
  if echo "$_ps" | grep '[o]ffline_egress_guard.sh' >/dev/null 2>&1 ||
     pid_alive "$R/var/run/codex-offline-egress.pid"; then
    echo "egress_guard=running"
    add_reason "egress_guard=running"
  else
    echo "egress_guard=stopped"
  fi
  if echo "$_ps" | grep '[u]sb_eth_service.sh' >/dev/null 2>&1 ||
     pid_alive "$R/var/run/codex-usb-eth-worker.pid"; then
    echo "usb_eth_worker=running"
    add_reason "usb_eth_worker=running"
  else
    echo "usb_eth_worker=stopped"
  fi
  if echo "$_ps" | grep '[c]odex_androidtv' >/dev/null 2>&1 ||
     echo "$_ps" | grep '[a]ndroidtv_service.sh' >/dev/null 2>&1; then
    echo "androidtv=running"
    add_reason "androidtv=running"
  else
    echo "androidtv=stopped"
  fi
  if echo "$_ps" | grep '[c]odex_bt_pair_agent' >/dev/null 2>&1 ||
     echo "$_ps" | grep '[c]odex_bthid_keyboard' >/dev/null 2>&1 ||
     echo "$_ps" | grep '[c]odex_webos' >/dev/null 2>&1 ||
     echo "$_ps" | grep '[w]ebos_service.sh' >/dev/null 2>&1 ||
     echo "$_ps" | grep '[c]odex_hubd' >/dev/null 2>&1 ||
     echo "$_ps" | grep '[h]ubd_service.sh' >/dev/null 2>&1 ||
     echo "$_ps" | grep '[c]odex_ble' >/dev/null 2>&1 ||
     echo "$_ps" | grep '[b]le_service.sh' >/dev/null 2>&1 ||
     echo "$_ps" | grep '[u]sb_port_service.sh' >/dev/null 2>&1 ||
     echo "$_ps" | grep '[r]ecovery_ap.sh' >/dev/null 2>&1 ||
     echo "$_ps" | grep '[c]odex_portal' >/dev/null 2>&1 ||
     echo "$_ps" | grep '[c]odex_dhcpd' >/dev/null 2>&1; then
    echo "other_codex_daemons=running"
    add_reason "other_codex_daemons=running"
  else
    echo "other_codex_daemons=stopped"
  fi

  if grep " $HAL_PATH " "$R/proc/mounts" >/dev/null 2>&1; then
    echo "hal_mount=bound"
    add_reason "hal_mount=bound"
  else
    echo "hal_mount=stock"
  fi
  if grep -F "$PROBE_MARK" "$R$HOSTS" >/dev/null 2>&1; then
    echo "touch_probe=present"
    add_reason "touch_probe=present"
  else
    echo "touch_probe=absent"
  fi

  emit_network_state
  if [ -z "$_reasons" ]; then
    echo "active_off=yes"
  else
    echo "active_off=no"
    echo "still_active=$_reasons"
  fi
}

inspect_ssh() {
  [ -f "$R/etc/init.d/rcS" ] &&
    grep -F tdeenable "$R/etc/init.d/rcS" >/dev/null 2>&1 &&
    grep -F /usr/sbin/dropbear "$R/etc/init.d/rcS" >/dev/null 2>&1 ||
    die "The hub's boot script (/etc/init.d/rcS) doesn't start Dropbear, so SSH wouldn't come back after the reboot."
  [ -r "$R/etc/tdeenable" ] ||
    die "/etc/tdeenable is missing or unreadable, so SSH wouldn't start after the reboot."
  [ -x "$R/usr/sbin/dropbear" ] ||
    die "/usr/sbin/dropbear is missing or not executable, so SSH wouldn't start after the reboot."
  if [ "$(sed -n 1p "$R/usr/sbin/dropbear" 2>/dev/null)" = "#!/bin/sh" ]; then
    target=$(sed -n 's/^exec \([^ ]*\).*/\1/p' "$R/usr/sbin/dropbear")
    if [ -z "$target" ] || [ ! -x "$R$target" ]; then
      die "/usr/sbin/dropbear runs ${target:-nothing}, which is missing or not executable, so SSH wouldn't start after the reboot."
    fi
  fi
  if [ ! -r "$R/home/root/.ssh/authorized_keys" ] ||
     ! grep '[^ 	]' "$R/home/root/.ssh/authorized_keys" >/dev/null 2>&1; then
    die "/home/root/.ssh/authorized_keys is missing or empty, so SSH key login wouldn't work after the reboot."
  fi
  if [ -r "$R/etc/dropbear/dropbear_rsa_host_key" ] && [ -s "$R/etc/dropbear/dropbear_rsa_host_key" ]; then
    :
  elif [ ! -e "$R/etc/dropbear/dropbear_rsa_host_key" ] && [ -x "$R/usr/sbin/dropbearkey" ]; then
    if [ "$(sed -n 1p "$R/usr/sbin/dropbearkey" 2>/dev/null)" = "#!/bin/sh" ]; then
      key_target=$(sed -n 's/^exec \([^ ]*\).*/\1/p' "$R/usr/sbin/dropbearkey")
      if [ -z "$key_target" ] || [ ! -x "$R$key_target" ]; then
        die "/etc/dropbear/dropbear_rsa_host_key is missing and /usr/sbin/dropbearkey runs ${key_target:-nothing}, which is missing, so SSH wouldn't start after the reboot."
      fi
    fi
  else
    die "/etc/dropbear/dropbear_rsa_host_key is missing or empty and /usr/sbin/dropbearkey isn't executable, so SSH wouldn't start after the reboot."
  fi
}

inspect_remotes() {
  _force=$1
  if ps_out | grep '[r]f.pairing' >/dev/null 2>&1; then
    if [ "$_force" = "1" ]; then
      echo "warning=A remote pairing window is open on the hub (--force)."
      echo "rf_check=forced"
      return 0
    fi
    die "A remote pairing window is open on the hub; close it and try again (or pass --force)."
  fi
  if [ ! -x "$R/data/codex/bin/codex_hal_ltcp" ]; then
    if grep " $HAL_PATH " "$R/proc/mounts" >/dev/null 2>&1; then
      if [ "$_force" = "1" ]; then
        echo "warning=Patched hal is mounted and codex_hal_ltcp is missing (--force)."
        echo "rf_check=forced"
        return 0
      fi
      die "A patched hal is running and /data/codex/bin/codex_hal_ltcp is missing, so paired remotes couldn't be checked."
    fi
    echo "rf_check=skipped"
    return 0
  fi
  _rf=$("$R/data/codex/bin/codex_hal_ltcp" rf.info '{}' 8 2>&1) || true
  _parsed=$(echo "$_rf" | awk '
    { line = line " " $0 }
    END {
      if (line !~ /"code"[ \t]*:[ \t]*200/) { print "INVALID"; exit }
      n = split(line, parts, "{")
      for (i = 1; i <= n; i++) {
        obj = parts[i]
        sub(/\}.*$/, "", obj)
        if (obj ~ /"DeviceIndex"/) {
          eq = ""; idx = "?"
          if (match(obj, /"EquadID"[ \t]*:[ \t]*"?[0-9]+"?/)) {
            s = substr(obj, RSTART, RLENGTH)
            sub(/^.*:[ \t]*"?/, "", s); sub(/"?$/, "", s); eq = s
          }
          if (match(obj, /"DeviceIndex"[ \t]*:[ \t]*"?[0-9]+"?/)) {
            s = substr(obj, RSTART, RLENGTH)
            sub(/^.*:[ \t]*"?/, "", s); sub(/"?$/, "", s); idx = s
          }
          if (eq != "") {
            cnt[eq]++
            slots[eq] = (cnt[eq] > 1 ? slots[eq] ", " idx : idx)
          }
        }
      }
      dups = ""
      split("16414 16422 16423", noscr, " ")
      for (k = 1; k <= 3; k++) {
        m = noscr[k]
        if (cnt[m] > 1) dups = (dups != "" ? dups "; " : "") m " (slots " slots[m] ")"
      }
      print "DUPS=" dups
      if (cnt["16417"] > 1) print "SCREEN=" slots["16417"]
    }')
  if [ "$_parsed" = "INVALID" ]; then
    if [ "$_force" = "1" ]; then
      echo "warning=The hub radio didn't list its paired remotes (--force); if duplicate remotes without a screen are paired, the stock hal will hang."
      echo "rf_check=forced"
      return 0
    fi
    die "The hub's radio didn't list its paired remotes (rf.info failed); pass --force to turn off without checking."
  fi
  _dups=$(echo "$_parsed" | sed -n 's/^DUPS=//p')
  _scr=$(echo "$_parsed" | sed -n 's/^SCREEN=//p')
  if [ -n "$_scr" ]; then
    echo "warning=Two remotes with a screen (EquadID 16417, slots $_scr) are paired; the stock hal serves one of them at a time."
  fi
  if [ -n "$_dups" ]; then
    if [ "$_force" = "1" ]; then
      echo "warning=Duplicate remotes without a screen are paired (EquadID $_dups); the stock hal hangs on them (--force)."
      echo "rf_check=forced"
      return 0
    fi
    die "More than one remote without a screen of the same model is paired (EquadID $_dups). The stock hal hangs on duplicate remotes; unpair the extra ones in Settings -> Remotes first (or pass --force)."
  fi
  echo "rf_check=ok"
}

inspect_wifi() {
  _force=$1
  if [ ! -r "$R$WPA_CONF" ] || ! grep '^[ 	]*network[ 	]*=[ 	]*{' "$R$WPA_CONF" >/dev/null 2>&1; then
    if [ "$_force" = "1" ]; then
      echo "warning=/etc/wpa_supplicant.conf has no network={ block (--force); USB Ethernet won't start when Melodious is off, so the hub may be unreachable."
      echo "wifi_check=forced"
      return 0
    fi
    die "/etc/wpa_supplicant.conf has no network={ block. USB Ethernet doesn't run when Melodious is off, so the hub wouldn't join Wi-Fi after the reboot (configure Wi-Fi first, or pass --force)."
  fi
  echo "wifi_check=ok"
}

inspect_provision() {
  _force=$1
  _state=unprovisioned
  if [ -r "$R$PREFS" ] && [ -s "$R$PREFS" ]; then
    _state=$(awk '
      { line = line " " $0 }
      END {
        if (line !~ /"mode"[ \t]*:[ \t]*[23]/ || line !~ /"accountId"[ \t]*:[ \t]*"[^"]+"/ || line !~ /"authToken"[ \t]*:[ \t]*"[^"]+"/) {
          print "unprovisioned"
        } else if (line ~ /"authToken"[ \t]*:[ \t]*"local"/) {
          print "local_account"
        } else {
          print "cloud"
        }
      }' "$R$PREFS")
  fi
  echo "provision_state=$_state"
  if [ "$_state" = "local_account" ] || [ "$_state" = "unprovisioned" ]; then
    _msg="This hub is $_state (/data/luaworks/provision/preferences); re-provisioning it in the Harmony app runs cleanDataFolder(\"/data\") and wipes root SSH and /data/codex."
    if [ "$_force" = "1" ]; then
      echo "warning=$_msg (--force)"
      return 0
    fi
    die "$_msg Pass --force only if you intend to wipe /data/codex and root SSH."
  fi
}

check_off() {
  _force=$1
  [ -d "$R/data/codex" ] || die "Melodious isn't installed on this hub: /data/codex is missing."
  inspect_ssh
  _rep=$(report_off)
  if echo "$_rep" | grep '^active_off=yes$' >/dev/null 2>&1; then
    echo "$_rep"
    return 0
  fi
  inspect_remotes "$_force"
  inspect_wifi "$_force"
  inspect_provision "$_force"
  echo "$_rep"
}

apply_off() {
  _force=$1
  [ -d "$R/data/codex" ] || die "Melodious isn't installed on this hub: /data/codex is missing."
  inspect_ssh
  inspect_remotes "$_force"
  inspect_wifi "$_force"
  inspect_provision "$_force"
  for _p in $BOOTSTRAP_ALWAYS; do
    if [ ! -f "$R$_p" ] || ! grep -F "$MARKER" "$R$_p" >/dev/null 2>&1; then
      die "$_p does not yet support $MARKER; bootstrap gate scripts first."
    fi
  done

  trap '' HUP PIPE
  stamp=$(date -u +%Y%m%d-%H%M%S)
  mkdir -p "$R/etc" || die "Couldn't access /etc."
  if ! { echo "off $stamp" > "$R$MARKER.codex-new" &&
         chmod 644 "$R$MARKER.codex-new" &&
         mv -f "$R$MARKER.codex-new" "$R$MARKER"; }; then
    rm -f "$R$MARKER.codex-new"
    die "Couldn't write $MARKER; nothing changed."
  fi
  rm -f "$R$LEGACY_MARKER"

  if grep " $HAL_PATH " "$R/proc/mounts" >/dev/null 2>&1; then
    mkdir -p "$R/var/run" 2>/dev/null || true
    touch "$R$MULTI_PENDING" 2>/dev/null || true
  fi

  if [ -x "$R/data/codex/offline_egress_guard.sh" ]; then
    "$R/data/codex/offline_egress_guard.sh" >/dev/null 2>&1 || true
  fi

  if wifi_off_active; then
    wpa_cli -i ath0 reconnect >/dev/null 2>&1 || true
    rm -f "$R$WIFI_OFF_STATE" "$R$WIFI_OFF_STATE.failed"
    echo "wifi_reconnected=yes"
    _w=0
    while [ "$_w" -lt "$WIFI_WAIT" ] && [ -z "$(wifi_ipv4)" ]; do
      sleep 1
      _w=$((_w + 1))
    done
  fi

  emit_boot_stamp
  emit_network_state
  echo "result=off"
}

expected_hal_kind() {
  _two=$(cat "$R$TWO_SCREEN_CONF" 2>/dev/null || true)
  case "$_two" in
    1|once|serial|serial-once)
      if [ -f "$R$HAL_REMOTES" ]; then
        echo "two-screen"
        return 0
      fi
      ;;
  esac
  # rcS.local binds the same copy for USB Ethernet, and for multi-remote when it
  # is all that carries it.
  if [ -f "$R$HAL_REMOTES" ]; then
    if grep '^ENABLED=1$' "$R$USB_ETH_CONF" >/dev/null 2>&1 ||
       { [ "$(cat "$R$MULTI_REMOTE_CONF" 2>/dev/null || true)" = "1" ] && [ ! -f "$R$HAL_MULTI" ]; }; then
      echo "shared-copy"
      return 0
    fi
  fi
  if [ "$(cat "$R$MULTI_REMOTE_CONF" 2>/dev/null || true)" = "1" ] && [ -f "$R$HAL_MULTI" ]; then
    echo "multi-remote"
    return 0
  fi
  echo "stock"
}

hal_matches_expected() {
  _want=$1
  _want_md5=${2:-}
  _bound=no
  grep " $HAL_PATH " "$R/proc/mounts" >/dev/null 2>&1 && _bound=yes
  _md5=$(md5sum "$R$HAL_PATH" 2>/dev/null | awk '{ print $1 }')
  # the restart may have built the copy for USB Ethernet since _want was read
  case "$_want:$(expected_hal_kind)" in stock:two-screen|stock:shared-copy|multi-remote:two-screen|multi-remote:shared-copy) _want=shared-copy _want_md5= ;; esac
  case "$_want" in
    two-screen|shared-copy)
      _exp=${_want_md5:-$(md5sum "$R$HAL_REMOTES" 2>/dev/null | awk '{ print $1 }')}
      # or an earlier copy that rcS.local still binds
      [ "$_bound" = "yes" ] && [ -n "$_exp" ] &&
        { [ "$_md5" = "$_exp" ] || [ "$_md5" = "904560dfaa3dc84a175524c2a80ec240" ] || [ "$_md5" = "b23827aa94da1240f1442bd4821be144" ] || [ "$_md5" = "a9105d66f3e7c683ce670541629b831c" ]; }
      ;;
    multi-remote)
      _exp=${_want_md5:-$(md5sum "$R$HAL_MULTI" 2>/dev/null | awk '{ print $1 }')}
      [ "$_bound" = "yes" ] && [ -n "$_exp" ] && [ "$_md5" = "$_exp" ]
      ;;
    *) [ "$_bound" = "no" ] ;;
  esac
}

check_two_screen_load() {
  _out=$("$R$HAL_REMOTES" -h 2>&1; rc=$?; echo; echo "rc=$rc")
  if echo "$_out" | grep 'Usage:' >/dev/null 2>&1 &&
     echo "$_out" | grep '^rc=1$' >/dev/null 2>&1; then
    echo "two_screen_load_check=ok"
    return 0
  fi
  echo "two_screen_load_check=failed"
  die "The hub could not start $HAL_REMOTES; Melodious was left off and the hub was not restarted."
}

check_on() {
  [ -d "$R/data/codex" ] || die "Melodious isn't installed on this hub: /data/codex is missing."
  emit_boot_stamp
  _want=$(expected_hal_kind)
  echo "expected_hal=$_want"
  if [ "$_want" = "two-screen" ] || [ "$_want" = "shared-copy" ]; then
    check_two_screen_load
  fi
  _marker=absent
  [ -f "$R$MARKER" ] && _marker=present
  _legacy=absent
  [ -f "$R$LEGACY_MARKER" ] && _legacy=present
  echo "marker=$_marker"
  echo "legacy_marker=$_legacy"
  _webui=stopped
  ps_out | grep '[c]odex_webui' >/dev/null 2>&1 && _webui=running
  echo "webui=$_webui"
  if [ "$_marker" = "absent" ] && [ "$_legacy" = "absent" ] &&
     [ "$_webui" = "running" ] && hal_matches_expected "$_want"; then
    echo "already_on=yes"
  else
    echo "already_on=no"
  fi
}

apply_on() {
  [ -d "$R/data/codex" ] || die "Melodious isn't installed on this hub: /data/codex is missing."
  _want=$(expected_hal_kind)
  if [ "$_want" = "two-screen" ] || [ "$_want" = "shared-copy" ]; then
    check_two_screen_load
  fi
  trap '' HUP PIPE
  emit_boot_stamp
  rm -f "$R$MARKER" "$R$LEGACY_MARKER" || die "Couldn't remove $MARKER."
  if [ -e "$R$MARKER" ] || [ -e "$R$LEGACY_MARKER" ]; then
    die "Couldn't remove $MARKER."
  fi
  echo "expected_hal=$_want"
  echo "result=on"
}

verify_on() {
  _want=${1:-stock}
  emit_boot_stamp
  _missing=""
  add_missing() { _missing="${_missing:+$_missing, }$1"; }
  if [ -f "$R$MARKER" ]; then
    echo "marker=present"
    add_missing "marker=present"
  else
    echo "marker=absent"
  fi
  if [ -f "$R$LEGACY_MARKER" ]; then
    echo "legacy_marker=present"
    add_missing "legacy_marker=present"
  else
    echo "legacy_marker=absent"
  fi
  if ps_out | grep '[c]odex_webui' >/dev/null 2>&1; then
    echo "webui=running"
  else
    echo "webui=stopped"
    add_missing "webui=stopped"
  fi
  if grep " $HAL_PATH " "$R/proc/mounts" >/dev/null 2>&1; then
    echo "hal_mount=bound"
  else
    echo "hal_mount=stock"
  fi
  _md5=$(md5sum "$R$HAL_PATH" 2>/dev/null | awk '{ print $1 }')
  echo "hal_md5=$_md5"
  echo "hal_gates=$(cat "$R$HAL_GATES" 2>/dev/null || true)"
  if ! hal_matches_expected "$_want" "${2:-}"; then
    add_missing "hal!=$_want"
  fi
  if [ -z "$_missing" ]; then
    echo "active_on=yes"
  else
    echo "active_on=no"
    echo "missing_on=$_missing"
  fi
}

MODE=${1:-}
FORCE=0
[ "${2:-}" = "--force" ] && FORCE=1

case "$MODE" in
  check) check_off "$FORCE" ;;
  apply) apply_off "$FORCE" ;;
  verify-off) report_off ;;
  check-on) check_on ;;
  apply-on) apply_on ;;
  verify-on) verify_on "${2:-stock}" "${3:-}" ;;
  *) echo "usage: $0 {check|apply} [--force] | verify-off | check-on | apply-on | verify-on <hal>" >&2; exit 2 ;;
esac
"""


def boot_changed(before: dict[str, list[str]], after: dict[str, list[str]]) -> bool:
    """True when post-reboot boot_id, btime, or uptime proves a reboot happened."""
    b_id = (before.get("boot_id") or [""])[0].strip()
    a_id = (after.get("boot_id") or [""])[0].strip()
    if b_id and a_id:
        return a_id != b_id
    b_bt = (before.get("btime") or [""])[0].strip()
    a_bt = (after.get("btime") or [""])[0].strip()
    if b_bt.isdigit() and a_bt.isdigit() and a_bt != b_bt:
        return True
    b_up = (before.get("uptime_s") or [""])[0].strip()
    a_up = (after.get("uptime_s") or [""])[0].strip()
    if b_up.isdigit() and a_up.isdigit() and int(a_up) < int(b_up):
        return True
    return False


def step(text: str) -> None:
    print(f"\n== {text} ==")


def info(text: str) -> None:
    print(f"  {text}")


def kv(text: str) -> None:
    print(text)


def warn_experimental_turn_off_on() -> None:
    """Prominent EXPERIMENTAL banner for --turn-off/--turn-on, before any action."""
    line = "!" * 78
    print("")
    print(line)
    for text_line in EXPERIMENTAL_TURN_OFF_WARNING.split("\n"):
        print(f"!! {text_line}")
    print(line)


def fail(message: str) -> None:
    plain = plain_error_for(message)
    if plain is not None:
        _key, what, nxt = plain
        print(f"\n{what} {nxt}", file=sys.stderr)
    print(f"\nERROR: {message}", file=sys.stderr)
    sys.exit(1)


def prompt_if_missing(value: str | None, label: str, required: bool, no_prompt: bool) -> str:
    if value:
        return value
    if no_prompt:
        if required:
            raise RuntimeError(f"{label} is required")
        return ""
    entered = input(f"{label}: ").strip()
    if required and not entered:
        raise RuntimeError(f"{label} is required")
    return entered


def resolve_default_key_path() -> Path | None:
    ssh_dir = Path.home() / ".ssh"
    if not ssh_dir.is_dir():
        return None
    keys = [
        p
        for p in ssh_dir.glob("harmony_owner_*")
        if p.is_file() and not p.name.endswith(".pub")
    ]
    if not keys:
        return None
    return sorted(keys, key=lambda p: p.stat().st_mtime, reverse=True)[0]


def valid_hub_id(value: str) -> bool:
    return value.isdigit() and len(value) >= 4


def read_json_file(path: Path) -> object | None:
    try:
        return json.loads(path.read_text(encoding="utf-8"))
    except Exception:
        return None


def known_hubs_by_host() -> dict[str, str]:
    """Host -> Hub ID for every hub the root tool has handed off on this machine."""
    known = read_json_file(Path.home() / ".harmony-hub" / "known_hubs.json")
    found: dict[str, str] = {}
    if isinstance(known, dict):
        for host, entry in known.items():
            if not isinstance(entry, dict):
                continue
            hub_id = str(entry.get("hub_id", "")).strip()
            if valid_hub_id(hub_id):
                found[str(host).strip()] = hub_id
    last = read_json_file(Path.home() / ".harmony-hub" / "last_root.json")
    if isinstance(last, dict):
        hub_id = str(last.get("hub_id", "")).strip()
        host = str(last.get("host", "")).strip()
        if valid_hub_id(hub_id) and host and host not in found:
            found[host] = hub_id
    return found


def resolve_saved_hub_id(hub_host: str) -> tuple[str, Path] | None:
    """A saved Hub ID for this host, or None.

    Only host-scoped records are read. ``~/.harmony-hub/hub_id.txt`` and
    ``harmony_hub_id.txt`` hold whichever hub was rooted last, with no host and
    no hub identity, so a second hub set up from the same machine inherited the
    first hub's ID (#428). They are never read here.
    """
    candidate_paths: list[Path] = []
    home = Path.home()
    candidate_paths.extend(
        [
            home / ".harmony-hub" / "known_hubs.json",
            home / ".harmony-hub" / "last_root.json",
        ]
    )

    seen: set[Path] = set()
    for path in candidate_paths:
        if path in seen:
            continue
        seen.add(path)
        if not path.is_file():
            continue
        if path.name == "known_hubs.json":
            known = read_json_file(path)
            if isinstance(known, dict):
                entry = known.get(hub_host)
                if isinstance(entry, dict):
                    hub_id = str(entry.get("hub_id", "")).strip()
                    if valid_hub_id(hub_id):
                        return hub_id, path
            continue
        if path.name == "last_root.json":
            last = read_json_file(path)
            if isinstance(last, dict) and str(last.get("host", "")) == hub_host:
                hub_id = str(last.get("hub_id", "")).strip()
                if valid_hub_id(hub_id):
                    return hub_id, path
            continue
    return None


HUB_PREFERENCES_PATH = "/data/luaworks/provision/preferences"
HUB_REPORTED_ID_KEYS = (
    "activeRemoteId",
    "active_remote_id",
    "remoteId",
    "remote_id",
    "hubId",
    "hub_id",
    "GlobalRemoteId",
    "globalRemoteId",
    "global_remote_id",
)


def hub_reported_hub_id_command() -> str:
    """Remote shell snippet that prints what this hub reports as its own ID."""
    return f"cat {HUB_PREFERENCES_PATH} 2>/dev/null || true"


def extract_reported_hub_ids(text: str) -> list[str]:
    """Hub IDs the hub itself reports in its provisioning preferences.

    ``cloudAuth`` is ``domain;accountId;globalRemoteId;token``; only the third
    field is a Hub ID, the second is the Logitech account and is left out so an
    account number can never be mistaken for this hub's ID.
    """
    ids: list[str] = []

    def add(value: str) -> None:
        value = value.strip()
        if valid_hub_id(value) and value not in ids:
            ids.append(value)

    for match in re.finditer(r'"?cloudAuth"?\s*[,=:]\s*"?([^"\n\r]+)', text, re.I):
        parts = [part.strip().strip('"') for part in match.group(1).split(";")]
        if len(parts) >= 3:
            add(parts[2])
    key_alt = "|".join(re.escape(name) for name in HUB_REPORTED_ID_KEYS)
    for pattern in (
        rf'"(?:{key_alt})"\s*:\s*"?(\d{{4,}})"?',
        rf'\b(?:{key_alt})\s*[,=:]\s*"?(\d{{4,}})"?',
    ):
        for match in re.finditer(pattern, text, re.I):
            add(match.group(1))
    return ids


def verify_hub_id_for_target(
    *,
    hub_id: str,
    hub_host: str,
    source: str,
    reported_ids: list[str],
    known_hubs: dict[str, str],
) -> str | None:
    """Why this Hub ID must not be written to this hub, or None when it may be.

    ``source`` is ``"explicit"``, ``"hub"`` (already on the hub) or ``"saved"``
    (a root-tool handoff file).

    The hub's own report wins: when this hub reports the ID, it is this hub's
    ID even if ``known_hubs`` still lists it at another address (DHCP moved
    the hub). The ID is refused as another hub's only when this hub does not
    report it: it reports a different one, or it reports none and a known hub
    at another address has it.
    """
    if hub_id in reported_ids:
        return None
    if reported_ids:
        return (
            f"Hub ID {hub_id} is not this hub's ID: the hub at {hub_host} reports "
            f"{', '.join(reported_ids)}. This run stopped before writing anything. "
            f"Re-run with --hub-id {reported_ids[0]}."
        )
    other_hosts = sorted(h for h, other in known_hubs.items() if other == hub_id and h != hub_host)
    if other_hosts:
        return (
            f"Hub ID {hub_id} already belongs to the hub at {other_hosts[0]}. "
            "Every hub needs its own Hub ID, so this run stopped before writing anything. "
            f"Set up the hub at {hub_host} with the ID that hub reports, or pass --hub-id with it."
        )
    if source == "saved" and not reported_ids:
        return (
            f"Hub ID {hub_id} came from a saved file on this computer, and the hub at {hub_host} "
            "does not report it, so it cannot be this hub's ID. This run stopped before writing "
            "anything. Pass --hub-id with the ID this hub reports."
        )
    return None


def update_known_hubs_for_reported_hub_id(
    *,
    hub_host: str,
    hub_id: str,
    known_hubs: dict[str, str],
) -> list[str]:
    """Point the host-scoped records at the host that reports this Hub ID.

    A hub that DHCP moved still reports its own ID, but ``known_hubs.json``
    has that ID at its old address. The hub itself is the authority, so the
    stale entries are replaced with one for ``hub_host`` (other hubs' entries
    are kept), and a ``last_root.json`` naming a stale host gets the new one.
    Best-effort: a local file problem must not stop an install the hub itself
    verified. Returns the stale hosts that were corrected.
    """
    stale_hosts = sorted(h for h, other in known_hubs.items() if other == hub_id and h != hub_host)
    if not stale_hosts:
        return []
    config_dir = Path.home() / ".harmony-hub"
    try:
        known_path = config_dir / "known_hubs.json"
        known = read_json_file(known_path)
        if not isinstance(known, dict):
            known = {}
        moved_entry: dict[str, object] = {}
        for host in stale_hosts:
            entry = known.get(host)
            if not moved_entry and isinstance(entry, dict):
                moved_entry = dict(entry)
            known.pop(host, None)
        moved_entry["host"] = hub_host
        moved_entry["hub_id"] = hub_id
        known[hub_host] = moved_entry
        config_dir.mkdir(parents=True, exist_ok=True)
        known_path.write_text(json.dumps(known, indent=2, sort_keys=True) + "\n", encoding="utf-8")

        last_path = config_dir / "last_root.json"
        last = read_json_file(last_path)
        if (
            isinstance(last, dict)
            and str(last.get("hub_id", "")).strip() == hub_id
            and str(last.get("host", "")).strip() in stale_hosts
        ):
            last["host"] = hub_host
            last_path.write_text(json.dumps(last, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    except OSError as exc:
        info(f"could not update the saved hub records for {hub_host} ({exc}); continuing")
        return []
    info(
        f"the hub at {hub_host} reports hub id {hub_id}, so the saved hub records "
        f"now point {hub_id} at {hub_host} (was {', '.join(stale_hosts)})"
    )
    return stale_hosts


def remote_quote(value: str) -> str:
    return shlex.quote(value)


def bin_manifest_names() -> list[str]:
    """Install binary list from payload/bin/MANIFEST.txt (canonical inventory)."""
    manifest = PAYLOAD / "bin" / "MANIFEST.txt"
    names: list[str] = []
    for line in manifest.read_text(encoding="utf-8").splitlines():
        parts = line.split()
        if len(parts) >= 2 and len(parts[0]) == 32:
            names.append(parts[-1])
    if not names:
        raise RuntimeError(f"no binaries listed in {manifest}")
    for name in names:
        path = PAYLOAD / "bin" / name
        if not path.is_file():
            raise RuntimeError(f"MANIFEST lists {name} but {path} is missing")
    return names


def flash_estimate(data: bytes, name: str) -> int:
    """Bytes a new file takes on the hub's jffs2: one zlib node (level 3, as
    jffs2 uses) per 4 KiB page, stored raw when that is smaller, plus the
    directory entry. Nodes are 4-byte aligned."""
    total = (JFFS2_DIRENT_HEADER + len(name.encode("utf-8")) + 3) & ~3
    for start in range(0, len(data), JFFS2_PAGE):
        page = data[start : start + JFFS2_PAGE]
        stored = min(len(zlib.compress(page, 3)), len(page))
        total += (JFFS2_NODE_HEADER + stored + 3) & ~3
    return total


def flash_estimate_size(size: int, name: str) -> int:
    """A safe upper bound for a file of `size` bytes: every page stored raw.

    Used for the pinned Dropbear before its bytes are fetched; jffs2 never
    takes more than this, so capacity planning stays conservative."""
    total = (JFFS2_DIRENT_HEADER + len(name.encode("utf-8")) + 3) & ~3
    for _start in range(0, size, JFFS2_PAGE):
        page = min(JFFS2_PAGE, size - _start)
        total += (JFFS2_NODE_HEADER + page + 3) & ~3
    return total


def free_old_copy_command(dest: str) -> str:
    """Hub shell for tier 2: stop what runs `dest`, then empty it (see
    Installer.free_old_copy). Prints "emptied" once the file is empty."""
    base = remote_quote(dest.rsplit("/", 1)[-1])
    return (
        f"killall {base} 2>/dev/null; n=0; "
        f"until cp /dev/null {remote_quote(dest)} 2>/dev/null; do n=$((n+1)); "
        f"[ $n -ge 15 ] && exit 1; [ $n -ge 5 ] && killall -9 {base} 2>/dev/null; sleep 1; done; "
        "echo emptied"
    )


# #575: the flash breadcrumb the trim below recovers, and its cap
# (BREADCRUMB_LOG_MAX_BYTES in payload/source/webui/config_paths.h).
BREADCRUMB_LOG = "/data/codex/last-boot.log"

# #575: trim an oversized /data/codex/last-boot.log as the installer's first
# hub command, before flash is measured. rc1's breadcrumb never trimmed, so
# hubs updating from it arrive with a multi-MB log that filled /data; the
# hub measures "almost no flash" while most of it is this junk. Self-contained
# (an rc1 hub's own script still has the wc bug), stock applets only, memory
# bounded by the cap (two counting passes, no arrays: the whole file is never
# held in memory), and it works on a completely full /data: when the rewrite
# is refused, the kept tail is already in RAM, the oversized original is
# removed and only the tail is written back. install_webui.ps1 and
# hub_update.sh carry the same command.
TRIM_BREADCRUMB_COMMAND = """f=/data/codex/last-boot.log
[ -f "$f" ] || exit 0
n=$(ls -l "$f" 2>/dev/null | awk '{print $5}')
case "$n" in ''|*[!0-9]*) exit 0 ;; esac
[ "$n" -le 32768 ] && exit 0
t=/var/volatile/codex-breadcrumb.keep
awk -v max=32768 'FNR == NR { total += length($0) + 1; next }
  { bytes = length($0) + 1; cum += bytes
    if (!started && cum - bytes >= total - max) started = 1
    if (started) print }' "$f" "$f" > "$t" 2>/dev/null || exit 0
if ! cat "$t" > "$f" 2>/dev/null; then
  [ "$n" -gt 262144 ] || exit 0
  rm -f "$f" || exit 0
  cat "$t" > "$f" 2>/dev/null || rm -f "$f"
fi
rm -f "$t"
m=$(ls -l "$f" 2>/dev/null | awk '{print $5}')
case "$m" in ''|*[!0-9]*) m=0 ;; esac
[ "$n" -gt "$m" ] && echo "freed $(( (n - m + 1023) / 1024 )) KB from an oversized log ($f)"
exit 0"""


def flash_margin(estimate: int) -> int:
    return FLASH_MARGIN_BYTES + estimate * FLASH_MARGIN_PERCENT // 100


def held_binary(dest: str) -> bool:
    """A held-open file whose old copy may be freed first (tier 2) by
    stopping its program: a binary in /data/codex/bin. Scripts are never
    emptied under a running shell, which reads them as it goes."""
    return dest.startswith(BIN_DIR + "/")


def sequential_flash_plan(steps: list[tuple[int, int, bool, bool, bool]], avail: int) -> tuple[bool, list[int], int]:
    """The one-file-at-a-time flash forecast all three installers make
    (install_webui.ps1 Get-SequentialFlashPlan and hub_update.sh's flash_short
    awk are copies; tools/installer_contract_smoke.py runs the same vectors
    through all three).

    steps: per changed file in install order, (new-copy flash, old-copy
    flash, held open, is a replace, may stop to free first). Tier 1 writes
    the new copy beside the live file: free flash must cover the whole new
    copy plus margin. Tier 2 (replaces only) frees the old copy first: only
    the growth plus margin. A replaced file a running process holds open
    keeps its old flash after a tier-1 rename, so that step gets no credit;
    tier 2 stops the process and does. So a held file that may be stopped
    (held_binary) takes tier 2 whenever tier 2 fits: its program is
    restarted at the end of the install anyway, and the flash comes back
    now instead of after the install (rc4 hub-VM gate: crediting nothing
    there needed 908 KB free on Hub 1's flash where 578 KB is enough).
    Returns (fits, tier-2 step indexes, start flash required).
    """
    cursor = avail
    net_before = 0
    required = 0
    fits = True
    tier2: list[int] = []
    for i, (new_cost, old_flash, held, replace, stoppable) in enumerate(steps):
        if new_cost == 0:
            cursor += old_flash
            net_before += old_flash
            continue
        need1 = new_cost + flash_margin(new_cost)
        need2 = max(0, new_cost - old_flash) + flash_margin(new_cost) if replace else need1
        credit = old_flash
        if held and stoppable and replace and cursor >= need2:
            tier2.append(i)
            need = need2
        elif cursor >= need1:
            need = need1
            if held:
                credit = 0
        elif replace and cursor >= need2:
            tier2.append(i)
            need = need2
        else:
            fits = False
            need = need2
            if replace:
                tier2.append(i)
        required = max(required, need - net_before)
        net_before += credit - new_cost
        cursor += credit - new_cost
    return fits, tier2, required


def capacity_placement(
    costs: list[tuple[int, int, int]], ram_free: int, cache_avail: int | None
) -> tuple[list[tuple[list[int], str]], int | None]:
    """Where an update's files are staged: the capacity planner all three
    installers follow (install_webui.ps1 Get-CapacityPlacement and
    desktop/src/hub-update.js capacityPlacement are line-for-line copies;
    tools/installer_contract_smoke.py runs tools/capacity/capacity.json's
    vectors through all three and requires the same answers).

    costs: per changed file in install order, (staged bytes, rollback bytes,
    bytes on /cache flash: the new copy plus its rollback copy). Returns
    (batches, refused): each batch is (file indexes, "ram" | "cache");
    refused is the index of a file that fits nowhere even alone (batches is
    then empty), else None.

    Preference order: everything in RAM (staged + rollback + the handoff
    budget + the RAM margin); else everything on /cache (its flash plus the
    handoff budget and the jffs2 margin, leaving stock its reserve, and only
    while CACHE_STAGE_RAM_FLOOR_BYTES of RAM stays for the install itself);
    else batches that each fit one of those, greedily in install order.
    """
    def fits(idx: list[int]) -> str:
        staged = sum(costs[i][0] for i in idx)
        rollback = sum(costs[i][1] for i in idx)
        on_cache = sum(costs[i][2] for i in idx) + HANDOFF_BUDGET_BYTES
        if ram_free >= staged + rollback + HANDOFF_BUDGET_BYTES + RAM_MARGIN_BYTES:
            return "ram"
        if (
            cache_avail is not None
            and ram_free >= CACHE_STAGE_RAM_FLOOR_BYTES
            and cache_avail >= on_cache + flash_margin(on_cache) + CACHE_MIN_FREE_BYTES
        ):
            return "cache"
        return ""

    if not costs:
        return [], None
    batches: list[tuple[list[int], str]] = []
    batch: list[int] = []
    placement = ""
    for i in range(len(costs)):
        where = fits(batch + [i])
        if where:
            batch, placement = batch + [i], where
            continue
        if batch:
            batches.append((batch, placement))
        where = fits([i])
        if not where:
            return [], i
        batch, placement = [i], where
    batches.append((batch, placement))
    return batches, None


def kib(value: int) -> str:
    return f"{(value + 1023) // 1024} KB"


def stage_suffix() -> str:
    """Random staging-dir suffix (the hub has no mktemp)."""
    return secrets.token_hex(6)


def tcp_open(host: str, port: int, timeout: float = 1.2) -> bool:
    try:
        with socket.create_connection((host, port), timeout=timeout):
            return True
    except OSError:
        return False


def wait_for_port(host: str, port: int, seconds: int, label: str) -> None:
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        if tcp_open(host, port):
            info(f"{label} is reachable on port {port}")
            return
        time.sleep(2)
    raise RuntimeError(f"{label} did not become reachable on port {port} within {seconds} seconds")


class Candidate:
    """One file the installer may place on the hub."""

    def __init__(
        self,
        dest: str,
        mode: str,
        kind: str,
        local: Path | None = None,
        text: str | None = None,
        sensitive: bool = False,
        condition: str = "always",
        blob: bytes | None = None,
        loader=None,
        expected_md5: str = "",
        expected_size: int = 0,
        expected_flash: int = 0,
    ) -> None:
        self.dest = dest
        self.mode = mode
        self.kind = kind  # binary | runtime | plugin | config
        self.local = local
        self.text = text
        self.blob = blob  # bytes built at install time (the multi-remote hal)
        self.loader = loader  # fetched at upload time, in memory (Dropbear)
        self.expected_md5 = expected_md5  # known without downloading (Dropbear)
        self.expected_size = expected_size
        self.expected_flash = expected_flash
        self.sensitive = sensitive
        self.condition = condition  # always | if-missing
        self.bytes = 0
        self.md5 = ""
        self.flash_bytes = 0
        self.action = "replace"  # replace | create | preserve | unchanged
        self.staged_name = ""
        # An identical (or, for Dropbear, equivalent) file already on the hub
        # that phase 1 hard-links, and the MD5 and size it has.
        self.link_source = ""
        self.link_md5 = ""
        self.link_bytes = 0
        self.linked = False  # phase 1 linked it rather than copying the payload
        self.staged = False  # its bytes are in the staging tree

    def data(self) -> bytes:
        if self.blob is not None:
            return self.blob
        if self.local is not None:
            return self.local.read_bytes()
        if self.loader is not None:
            return self.loader()
        return (self.text or "").encode("utf-8")

    def prepare(self) -> None:
        if self.expected_md5 and self.expected_size:
            # The pinned Dropbear: plan from its known size, MD5 and flash
            # cost, and fetch only if it has to be uploaded (then the pin is
            # verified). An upper-bound estimate would overstate a binary
            # this compressible and could block a hub that has room.
            self.bytes = self.expected_size
            self.md5 = self.expected_md5
            self.flash_bytes = self.expected_flash or flash_estimate_size(
                self.expected_size, self.dest.rsplit("/", 1)[-1] + NEW_SUFFIX
            )
            return
        data = self.data()
        self.bytes = len(data)
        self.md5 = hashlib.md5(data).hexdigest()
        self.flash_bytes = flash_estimate(data, self.dest.rsplit("/", 1)[-1] + NEW_SUFFIX)


MD5_HEX_RE = re.compile(r"^[0-9a-f]{32}$")
PERM_RE = re.compile(r"^-[r-][w-][xsS-][r-][w-][xsS-][r-][w-][xtT-]$")
FILE_STATUS_TYPES = ("absent", "regular", "symlink", "other")
STATUS_LINE_RE = re.compile(r"^file_status type=(\S+)(?: perm=(\S*) bytes=(\S*) md5=(\S*))? path=(.+)$")


def perm_to_mode(perm: str) -> str:
    """Octal mode from an `ls -l` permission string, e.g. -rwxr-xr-x -> 755."""
    if not PERM_RE.match(perm):
        raise ValueError(perm)
    special = 0
    digits = []
    for index, (shift, flag) in enumerate(((0, 4), (3, 2), (6, 1))):
        r, w, x = perm[1 + shift : 4 + shift]
        value = (4 if r == "r" else 0) + (2 if w == "w" else 0)
        if x in "xst":
            value += 1
        if x in "sStT":
            special |= flag
        digits.append(str(value))
    mode = "".join(digits)
    return f"{special}{mode}" if special else mode


def file_status_command(paths: list[str]) -> str:
    """One BusyBox-only probe for many paths (no stat/readlink on the hub)."""
    quoted = " ".join(remote_quote(p) for p in paths)
    return (
        f"for p in {quoted}; do "
        'if [ -L "$p" ]; then echo "file_status type=symlink path=$p"; '
        'elif [ -f "$p" ]; then set -- $(ls -l "$p"); m=$(md5sum "$p"); '
        'echo "file_status type=regular perm=$1 bytes=$5 md5=${m%% *} path=$p"; '
        'elif [ -e "$p" ]; then echo "file_status type=other path=$p"; '
        'else echo "file_status type=absent path=$p"; fi; done'
    )


def parse_file_status(paths: list[str], raw: str) -> dict[str, dict[str, str]]:
    """Validate probe output into {path: {path, kind, size, mode, md5}}.

    Strict: every requested path must appear exactly once with a known type;
    regular files need a valid permission string, decimal size, and 32-hex
    md5. Fails closed on anything else.
    """
    wanted = set(paths)
    states: dict[str, dict[str, str]] = {}
    for line in raw.splitlines():
        line = line.strip()
        if not line:
            continue
        match = STATUS_LINE_RE.match(line)
        if not match:
            raise RuntimeError(f"file-status: unexpected probe line: {line!r}")
        kind, perm, size, md5, path = match.groups()
        if path not in wanted:
            raise RuntimeError(f"file-status: probe reported unexpected path: {path!r}")
        if path in states:
            raise RuntimeError(f"file-status: probe reported {path} twice")
        if kind not in FILE_STATUS_TYPES:
            raise RuntimeError(f"file-status for {path} reported invalid type {kind!r}")
        if kind != "regular":
            if perm is not None:
                raise RuntimeError(f"file-status for {path}: {kind} with file fields: {line!r}")
            states[path] = {"path": path, "kind": kind, "size": "0", "mode": "", "md5": ""}
            continue
        try:
            mode = perm_to_mode(perm or "")
        except ValueError:
            raise RuntimeError(f"file-status for {path} reported invalid permissions {perm!r}")
        if not (size or "").isdigit():
            raise RuntimeError(f"file-status for {path} reported invalid size {size!r}")
        if not MD5_HEX_RE.match(md5 or ""):
            raise RuntimeError(f"file-status for {path}: regular file without a computed md5")
        states[path] = {"path": path, "kind": "regular", "size": size, "mode": mode, "md5": md5}
    missing = wanted - set(states)
    if missing:
        raise RuntimeError(f"file-status: probe output missing {sorted(missing)}")
    return states


class Installer:
    usb_eth = False  # usb_eth.conf has ENABLED=1; run() reads it

    def __init__(self, args: argparse.Namespace) -> None:
        self.args = args
        self.key_path = Path(args.key_path).expanduser().resolve()
        self.first_install = False
        self.stage = ""
        self.preserve_stage = False
        self.candidates: list[Candidate] = []
        # Whether the multi-remote hal runs now; None until checked (--multi-remote only).
        self.hal_bound: bool | None = None
        # Module names in the hub's /proc/modules, read once when needed.
        self.loaded_modules: set[str] | None = None
        # md5 of the hal that runs now, and what the hub says about multi-remote;
        # None until checked (--two-screen or --multi-remote only).
        self.running_hal: str | None = None
        self.running_hal_facts: dict[str, str] = {}
        self.probe: dict[str, dict[str, str]] = {}
        self.handoff_estimate = 0
        self.forward_total = 0
        self.rollback_total = 0
        self.staged_total = 0
        self.ram_free_bytes = 0
        self.ram_required_bytes = 0
        # #453: where the candidates and the rollback copies are staged
        # ("ram" under /var/volatile, or "cache" on the mtd5 flash), the
        # batches the install is split into, and the numbers behind both.
        self.work_root = ""
        self.stage_placement = "ram"
        self.is_kernel6 = False
        self.cache_avail: int | None = None
        self.cache_total = 0
        self.cache_note = ""
        self.cache_ota_note = ""
        self.cache_space_note = ""
        self.batches: list[list[Candidate]] = []
        self.batch_placements: list[str] = []
        self.batch_index = 0
        # The batch being installed right now (None before the install starts).
        self.current_batch: list[Candidate] | None = None
        self.placement_shortfall = 0
        self.placement_reason = ""
        self.verdict = VERDICT_VALIDATION
        self.verdict_reasons: list[str] = []
        self.generations = {"handoff": 0, "resource": 0, "settings": 0, "update": 0}
        self.handoff_dirs: list[str] = []
        self.changed: list[dict[str, object]] = []
        self.new_copies: list[str] = []
        self.hub_id = ""
        # Flash, from codex_flash_free; None when it couldn't be measured.
        self.flash_helper = ""
        self.flash_avail: int | None = None
        self.flash_total = 0
        self.flash_written = 0
        self.flash_required = 0
        self.flash_released = 0
        self.flash_note = ""
        # Files a running process has open (HELD_OPEN_SCAN): replacing one of
        # these keeps its old copy's flash until that process stops.
        self.held_open_paths: set[str] = set()
        # The handoff backup this run wrote to flash, if any: the one thing a
        # rollback that cannot find room may give back (see restore_item).
        self.run_handoff_dir = ""
        # Capacity plan chosen by build_plans (see plan_install): the normal
        # two-phase commit, or the sequential low-flash install. Defaults
        # keep the historical two-phase behaviour until planning runs.
        self.install_mode = "two-phase"
        self.handoff_on_flash = True
        self.handoff_ram_dir = ""
        self.tier2_dests: list[str] = []
        # Destinations whose old copy this run really freed before writing
        # the new one: planned tier 2, or tier 1 that ran out of flash.
        self.tier2_used: list[str] = []
        self.plan_fits = True
        self.plan_prune_credit = 0
        self.plan_needs_prune = False
        self.pruned_to_one = False
        self.flash_shortfall_bytes = 0
        self.copies_flash = 0
        # Backup generations by kind from the last scan: kind -> oldest-first
        # [(path, raw bytes, files)]; update-backups are never listed here.
        self.backup_gens_by_kind: dict[str, list[tuple[str, int, int]]] = {}
        # "preflight" when the measured check blocked, "phase1" when a copy failed.
        self.capacity_stage = ""
        self.root_tool_stages: list[dict[str, object]] = []
        # Size of /pkg/moosehead, or None when the hub has no Extender package.
        self.moosehead_bytes: int | None = None
        self.moosehead_files = 0
        # The fetched Dropbear bytes, kept in memory for this run only.
        self._dropbear_bytes: bytes | None = None
        # Inode of each Dropbear copy, by path.
        self.dropbear_copies: dict[str, str] = {}
        # Hard-link count of each, by path.
        self.dropbear_links: dict[str, int] = {}
        # Dead legacy data cleanup: positively identified items, each
        # {"class", "path", "bytes", "files"}; probe paths for temp files.
        self.legacy_items: list[dict[str, object]] = []
        self.temp_probe_paths: list[str] = []
        # Dead legacy data found by scan_legacy_cleanup():
        # {"class", "path", "bytes", "files"} per removal target.
        self.legacy_items: list[dict[str, object]] = []
        # Harmony-NG leftovers found by scan_harmony_ng(): (kind, path, target).
        self.harmony_ng_found: list[tuple[str, str, str]] = []
        # The ones backed up and removed before the probe (path -> link target).
        self.harmony_ng_remove: dict[str, str] = {}
        self.harmony_ng_backup = ""

    # ------------------------------------------------------------------ ssh

    def ssh_base_args(self) -> list[str]:
        return [
            "ssh",
            "-p",
            str(self.args.port),
            "-i",
            str(self.key_path),
            "-o",
            "IdentitiesOnly=yes",
            "-o",
            "BatchMode=yes",
            "-o",
            "StrictHostKeyChecking=accept-new",
            "-o",
            "ServerAliveInterval=10",
            "-o",
            "ServerAliveCountMax=3",
            f"{self.args.ssh_user}@{self.args.hub_host}",
        ]

    def run_remote_raw(self, command: str, timeout: int = 90) -> tuple[int, bytes, str]:
        """Like run_remote_rc, with stdout left as bytes (for reading a binary)."""
        proc = subprocess.run(
            self.ssh_base_args() + [command],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            timeout=timeout,
            check=False,
        )
        return proc.returncode, proc.stdout, proc.stderr.decode("utf-8", "replace")

    def read_remote_bytes(self, path: str, timeout: int = 120) -> bytes:
        code, out, err = self.run_remote_raw(f"cat {remote_quote(path)}", timeout=timeout)
        if code != 0:
            raise RuntimeError(f"could not read {path} from the hub (exit {code}): {err.strip()}")
        return out

    def run_remote_rc(
        self,
        command: str,
        input_bytes: bytes | None = None,
        timeout: int = 90,
    ) -> tuple[int, str, str]:
        proc = subprocess.run(
            self.ssh_base_args() + [command],
            input=input_bytes,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            timeout=timeout,
            check=False,
        )
        return (
            proc.returncode,
            proc.stdout.decode("utf-8", "replace"),
            proc.stderr.decode("utf-8", "replace"),
        )

    def run_remote(
        self,
        command: str,
        input_bytes: bytes | None = None,
        timeout: int = 90,
        quiet: bool = False,
    ) -> str:
        code, stdout, stderr = self.run_remote_rc(command, input_bytes, timeout)
        if code != 0:
            message = "ssh failed with exit {code}\ncommand={cmd}\nstdout={out}\nstderr={err}".format(
                code=code,
                cmd=command,
                out=stdout,
                err=stderr,
            )
            if "Permission denied" in stderr:
                message += "\n" + SSH_KEY_HINT
            raise RuntimeError(message)
        if stderr.strip() and not quiet:
            print(stderr.strip())
        return stdout

    def remote_md5(self, path: str, timeout: int = 90) -> str:
        code, out, _err = self.run_remote_rc(f"md5sum {remote_quote(path)}", timeout=timeout)
        match = MD5_LINE_RE.match(out.strip()) if code == 0 else None
        return match.group(1) if match and match.group(2) == path else ""

    # ------------------------------------------------------------- staging

    def create_stage(self) -> None:
        step("Creating private staging tree")
        stage = f"{STAGE_PREFIX}{stage_suffix()}"
        if not re.match(r"^/var/volatile/codex-install-[0-9a-z]+$", stage):
            raise RuntimeError(f"unsafe staging path: {stage!r}")
        # mkdir fails if the path already exists, so the tree is ours alone.
        cmd = f"mkdir {remote_quote(stage)} && chmod 700 {remote_quote(stage)} && echo {remote_quote(stage)}"
        out = self.run_remote(cmd, timeout=30).strip()
        if out != stage:
            raise RuntimeError(f"staging tree creation echoed {out!r}, expected {stage!r}")
        self.stage = stage
        self.work_root = stage
        kv(f"staging_dir={self.stage}")
        info("mode=0700 owner-only volatile staging; deleted before exit unless rollback needs it")

    def create_cache_stage(self) -> None:
        """The same private 0700 tree on /cache flash, for a RAM-short hub."""
        step("Creating private staging tree on flash (/cache)")
        root = f"{CACHE_STAGE_PREFIX}{stage_suffix()}"
        if not re.match(r"^/cache/codex-install-[0-9a-z]+$", root):
            raise RuntimeError(f"unsafe staging path: {root!r}")
        cmd = f"mkdir {remote_quote(root)} && chmod 700 {remote_quote(root)} && echo {remote_quote(root)}"
        out = self.run_remote(cmd, timeout=30).strip()
        if out != root:
            raise RuntimeError(f"staging tree creation echoed {out!r}, expected {root!r}")
        self.work_root = root
        self.stage_placement = "cache"
        kv(f"staging_dir_flash={root}")
        info("mode=0700 owner-only staging on /cache flash; removed when the install ends")

    def sweep_cache_stages(self) -> None:
        """Remove /cache staging trees an earlier, crashed install left behind.

        Only this installer's own /cache/codex-install-<hex> folders, by exact
        name shape; nothing else on /cache is ever touched (the hub's own
        crash logs and Melodious's /cache/bin live there)."""
        code, out, _err = self.run_remote_rc(
            "for d in /cache/codex-install-*; do "
            '[ -d "$d" ] || continue; '
            'case "$d" in /cache/codex-install-*) ;; *) continue ;; esac; '
            'case "${d#/cache/codex-install-}" in ""|*[!a-z0-9]*) continue ;; esac; '
            'rm -rf "$d" && echo "swept=$d"; done; :',
            timeout=60,
        )
        if code != 0:
            return
        for line in out.splitlines():
            if line.startswith("swept="):
                kv(f"cache_stage_swept={line[len('swept='):]}")

    def upload_candidates(self, cands: list[Candidate] | None = None) -> None:
        step("Uploading candidates to staging")
        for index, cand in enumerate(cands if cands is not None else self.active_candidates()):
            if cand.link_source and not cand.staged:
                # The root tool's copy is hard-linked instead; its bytes are
                # never fetched (Dropbear) or uploaded.
                info(f"not uploading {cand.dest}: reusing {cand.link_source}")
                continue
            name = f"{index:02d}-{cand.dest.rsplit('/', 1)[-1]}"
            cand.staged_name = name
            remote = f"{self.work_root}/{name}"
            command = (
                f"cat > {remote_quote(remote)} && "
                f"chmod 600 {remote_quote(remote)}"
            )
            timeout = max(90, 45 + int(cand.bytes / 12000))
            data = cand.data()
            shown = "<hidden>" if cand.sensitive else cand.md5
            # #456: on a weak or flaky link an upload can stall partway and
            # time out. Resend just this file (partial removed first, md5
            # checked after each try) instead of aborting the whole install;
            # only a link that keeps dropping stops it, saying so plainly.
            last_error: Exception | None = None
            for attempt in range(1, 4):
                started = time.monotonic()
                try:
                    self.run_remote(command, data, timeout=timeout, quiet=True)
                    got = self.remote_md5(remote, timeout=30)
                    if got != cand.md5:
                        if cand.sensitive:
                            raise RuntimeError("staged sensitive candidate failed md5 verification")
                        raise RuntimeError(
                            f"staged md5 mismatch for {remote} after upload: "
                            f"expected {cand.md5} got {got or 'no answer'}"
                        )
                except (RuntimeError, subprocess.TimeoutExpired) as exc:
                    last_error = exc
                    if attempt < 3:
                        info(f"upload of {name} attempt {attempt} failed; removing the partial file and retrying")
                        try:
                            self.run_remote_rc(f"rm -f {remote_quote(remote)}", timeout=30)
                        except Exception:
                            pass
                        time.sleep(2)
                    continue
                last_error = None
                cand.staged = True
                kv(f"staged index={index} dest={cand.dest} bytes={cand.bytes} md5={shown} secs={time.monotonic() - started:.2f}")
                break
            if last_error is not None:
                raise RuntimeError(
                    f"upload of {cand.dest} to staging failed after 3 attempts: {last_error}. "
                    "The link to the hub keeps dropping, so move the hub closer to the router "
                    "or use a wired computer, then try again. Nothing changed on the hub."
                )

    def upload_flash_helper(self) -> None:
        if not FLASH_HELPER.is_file():
            self.flash_note = f"{FLASH_HELPER.relative_to(ROOT)} is missing"
            return
        remote = f"{self.stage}/{FLASH_HELPER_NAME}"
        self.run_remote(
            f"cat > {remote_quote(remote)} && chmod 700 {remote_quote(remote)}",
            FLASH_HELPER.read_bytes(),
            timeout=90,
            quiet=True,
        )
        self.flash_helper = remote
        info(f"staged flash probe {remote} (RAM only, never installed)")

    def convert_legacy_plugins(self) -> None:
        """Fetch only needed, uninstalled legacy TV plugins; failure leaves the old daemon active."""
        step("Converting legacy TV plugins")
        code, out, err = self.run_remote_rc("sh /data/codex/bundled_plugins.sh convert", timeout=180)
        for line in (out + err).splitlines():
            if line.strip():
                info(line.strip())
        if code != 0:
            info("legacy TV conversion is incomplete; the legacy daemon remains active")

    def retire_legacy_daemons(self) -> None:
        """Last of all, once the new software has started and answered: retire only installed replacements."""
        out = self.run_remote("sh /data/codex/bundled_plugins.sh retire", timeout=60, quiet=True)
        for line in out.splitlines():
            if line.strip():
                info(line.strip())

    def measure_flash(self) -> None:
        """Free flash from codex_flash_free; leaves flash_avail None on any doubt."""
        self.flash_avail = None
        if not self.flash_helper:
            return
        code, out, err = self.run_remote_rc(f"{remote_quote(self.flash_helper)} {FLASH_PATH}", timeout=30)
        match = re.search(
            r"^flash type=(0x[0-9a-f]+) total_bytes=(\d+) free_bytes=(\d+) avail_bytes=(\d+) path=(\S+)$",
            out.strip(),
            re.M,
        )
        if code != 0 or not match or match.group(5) != FLASH_PATH:
            self.flash_note = f"the flash probe didn't answer ({(err or out).strip()[:120] or f'exit {code}'})"
            return
        total, avail = int(match.group(2)), int(match.group(4))
        if not (1048576 <= total <= 64 * 1048576) or avail > total:
            self.flash_note = f"the flash probe reported an unlikely size (total {total}, available {avail})"
            return
        self.flash_total = total
        self.flash_avail = avail
        self.flash_note = ""

    def measure_cache(self) -> None:
        """Free flash on /cache (mtd5), where a RAM-short hub stages instead.

        Same probe, same doubts: None means "do not stage on /cache"."""
        self.cache_avail = None
        self.cache_total = 0
        self.cache_ota_note = ""
        self.cache_space_note = ""
        if self.is_kernel6:
            self.cache_note = "Linux 6.18 has no dedicated /cache flash partition"
            return
        mtd_code, mtd_out, _ = self.run_remote_rc(CACHE_MTD_PROBE, timeout=30)
        if mtd_code == 0 and mtd_out.strip() == "layout_r":
            self.cache_note = "Layout R has no /cache flash partition"
            return
        if not self.flash_helper:
            self.cache_note = "no flash probe was staged"
            return
        code, out, err = self.run_remote_rc(f"{remote_quote(self.flash_helper)} {CACHE_PATH}", timeout=30)
        match = re.search(
            r"^flash type=(0x[0-9a-f]+) total_bytes=(\d+) free_bytes=(\d+) avail_bytes=(\d+) path=(\S+)$",
            out.strip(),
            re.M,
        )
        if code != 0 or not match or match.group(5) != CACHE_PATH:
            self.cache_note = (
                f"the flash probe didn't answer for {CACHE_PATH} "
                f"({(err or out).strip()[:120] or f'exit {code}'})"
            )
            return
        if match.group(1) != "0x72b6":
            self.cache_note = f"{CACHE_PATH} is filesystem {match.group(1)}, not JFFS2 flash"
            return
        total, avail = int(match.group(2)), int(match.group(4))
        if not (1048576 <= total <= 64 * 1048576) or avail > total:
            self.cache_note = f"the flash probe reported an unlikely /cache size (total {total}, available {avail})"
            return
        self.cache_total = total
        self.cache_avail = avail
        self.cache_note = ""
        self.check_cache_ota()
        self.check_cache_space()

    def check_cache_ota(self) -> None:
        """A staged Logitech firmware download makes /cache unsafe to use.

        Stock writes /cache/tempOta, /cache/tempOta<version>.zip and
        /cache/ota-update.zip, and clears /cache before each download, so an
        artifact already there (or a download in progress) must keep this
        installer out of /cache. None means "do not stage on /cache".
        """
        self.cache_ota_note = ""
        if self.cache_avail is None:
            self.cache_ota_note = ""
            return
        code, out, err = self.run_remote_rc(CACHE_OTA_PROBE, timeout=30)
        found = [line[4:] for line in out.splitlines() if line.startswith("ota=")]
        if code == 0 and found:
            self.cache_ota_note = "a Logitech firmware update is staged there (" + ", ".join(found) + ")"
            self.cache_avail = None
            return
        if code != 0:
            # A probe that cannot answer is not proof that /cache is safe.
            self.cache_ota_note = f"the /cache update check didn't answer ({(err or out).strip()[:120] or f'exit {code}'})"
            self.cache_avail = None

    def check_cache_space(self) -> None:
        """Leave stock room to work: its crash logs and firmware writes need
        /cache too, and a full /cache makes the hub's own software fail.
        Placement also keeps CACHE_MIN_FREE_BYTES free (see capacity_placement)."""
        self.cache_space_note = ""
        if self.cache_avail is None:
            return
        if self.cache_avail < CACHE_MIN_FREE_BYTES:
            self.cache_space_note = (
                f"only {self.cache_avail} bytes are free there; at least {CACHE_MIN_FREE_BYTES} are "
                "left for the hub's own logs and firmware updates"
            )
            self.cache_avail = None

    def verify_stage_md5(self, cands: list[Candidate] | None = None) -> None:
        step("Verifying staged candidate MD5 (strict BusyBox format)")
        entries = [
            (c.staged_name, c.md5, c.dest)
            for c in (cands if cands is not None else self.active_candidates())
            if not c.sensitive and (c.staged or not c.link_source)
        ]
        if entries:
            paths = " ".join(remote_quote(f"{self.work_root}/{name}") for name, _, _ in entries)
            out = self.run_remote(f"md5sum {paths}", timeout=120)
            expected = {f"{self.work_root}/{name}": md5 for name, md5, _ in entries}
            seen: set[str] = set()
            for line in out.splitlines():
                match = MD5_LINE_RE.match(line.strip())
                if not match:
                    raise RuntimeError(f"unexpected md5sum output line: {line!r}")
                digest, path = match.group(1), match.group(2)
                if path not in expected:
                    raise RuntimeError(f"md5sum reported unexpected path: {path!r}")
                if digest != expected[path]:
                    raise RuntimeError(f"staged md5 mismatch for {path}: expected {expected[path]} got {digest}")
                seen.add(path)
            missing = set(expected) - seen
            if missing:
                raise RuntimeError(f"md5sum output missing entries: {sorted(missing)}")
        sensitive_paths = [
            f"{self.work_root}/{c.staged_name}"
            for c in (cands if cands is not None else self.active_candidates())
            if c.sensitive
        ]
        if sensitive_paths:
            out = self.run_remote("md5sum " + " ".join(remote_quote(p) for p in sensitive_paths), timeout=60)
            expected_s = {
                f"{self.work_root}/{c.staged_name}": c.md5
                for c in (cands if cands is not None else self.active_candidates())
                if c.sensitive
            }
            seen_s: set[str] = set()
            for line in out.splitlines():
                match = MD5_LINE_RE.match(line.strip())
                if not match or match.group(2) not in expected_s or match.group(1) != expected_s[match.group(2)]:
                    raise RuntimeError("staged sensitive candidate failed md5 verification")
                seen_s.add(match.group(2))
            if seen_s != set(expected_s):
                raise RuntimeError("staged sensitive candidate failed md5 verification")
        info("all staged candidates verified")

    # ----------------------------------------------------------- inventory

    def build_mqtt_config(self) -> str:
        broker = self.args.mqtt_broker or ""
        enabled = bool(broker) and not self.args.mqtt_disabled
        cfg = {
            "enabled": enabled,
            "name": "Harmony Hub",
            "clientId": self.args.mqtt_client_id,
            "baseTopic": self.args.mqtt_base_topic.strip("/"),
            "discoveryPrefix": self.args.mqtt_discovery_prefix.strip("/"),
            "haDiscovery": True,
            "pollSeconds": 10,
            "keepAlive": 60,
            "broker": {
                "host": broker,
                "port": self.args.mqtt_port,
                "username": self.args.mqtt_user or "",
                "password": self.args.mqtt_password or "",
            },
        }
        return json.dumps(cfg, separators=(",", ":")) + "\n"

    def mqtt_explicit(self) -> bool:
        return bool(getattr(self.args, "mqtt_explicit_supplied", False))

    def build_inventory(self) -> None:
        clean = self.args.clean_install
        candidates: list[Candidate] = []

        bin_names = bin_manifest_names()
        for name in bin_names:
            if name == "codex_webui":
                continue  # webui is installed last, after every noncritical file
            candidates.append(
                Candidate(f"/data/codex/bin/{name}", "755", "binary", local=PAYLOAD / "bin" / name)
            )
        candidates.append(
            Candidate("/usr/sbin/dropbear", "755", "binary", local=PAYLOAD / "scripts" / "dropbear")
        )
        candidates.append(
            Candidate("/usr/sbin/dropbearkey", "755", "binary", local=PAYLOAD / "scripts" / "dropbearkey")
        )
        # Dropbear is no longer inside the hub zip (antivirus products
        # quarantine it there). It is fetched from this release in memory only
        # when the hub does not already run one of our builds, or when the
        # root tool's copy can't be linked.
        candidates.append(
            Candidate(
                DROPBEAR_DEST,
                "755",
                "binary",
                loader=self.dropbear_bytes,
                expected_md5=DROPBEAR_PIN_MD5,
                expected_size=dropbear_source.DROPBEAR_SIZE,
                expected_flash=dropbear_source.DROPBEAR_FLASH_BYTES,
            )
        )

        candidates.extend(
            [
                Candidate("/data/codex/init.sh", "755", "runtime", local=PAYLOAD / "scripts" / "init.sh"),
                Candidate(
                    "/data/codex/offline_egress_guard.sh",
                    "755",
                    "runtime",
                    local=PAYLOAD / "scripts" / "offline_egress_guard.sh",
                ),
                Candidate(
                    "/data/codex/recovery_ap.sh", "755", "runtime", local=PAYLOAD / "scripts" / "recovery_ap.sh"
                ),
                Candidate(
                    "/data/codex/bundled_plugins.sh", "755", "runtime", local=PAYLOAD / "scripts" / "bundled_plugins.sh"
                ),
                Candidate(
                    "/data/codex/ble_service.sh", "755", "runtime", local=PAYLOAD / "scripts" / "ble_service.sh"
                ),
                Candidate(
                    "/data/codex/hubd_service.sh", "755", "runtime", local=PAYLOAD / "scripts" / "hubd_service.sh"
                ),
                Candidate(
                    "/data/codex/androidtv-input-presets.json", "644", "runtime",
                    local=PAYLOAD / "androidtv" / "input-presets.json",
                ),
                Candidate(
                    "/data/codex/usb_eth_service.sh", "755", "runtime", local=PAYLOAD / "scripts" / "usb_eth_service.sh"
                ),
                Candidate(
                    "/data/codex/usb_port_service.sh",
                    "755",
                    "runtime",
                    local=PAYLOAD / "scripts" / "usb_port_service.sh",
                ),
                Candidate(
                    "/data/codex/modules/usb-net/r8152.ko", "644", "runtime", local=PAYLOAD / "modules" / "usb-net" / "r8152.ko"
                ),
                Candidate(
                    "/data/codex/modules/usb-net/usbnet.ko", "644", "runtime", local=PAYLOAD / "modules" / "usb-net" / "usbnet.ko"
                ),
                Candidate(
                    "/data/codex/modules/usb-net/asix.ko", "644", "runtime", local=PAYLOAD / "modules" / "usb-net" / "asix.ko"
                ),
                Candidate(
                    "/data/codex/modules/usb-net/cdc_ether.ko", "644", "runtime", local=PAYLOAD / "modules" / "usb-net" / "cdc_ether.ko"
                ),
                Candidate(
                    "/data/codex/modules/usb-net/cdc_ncm.ko", "644", "runtime", local=PAYLOAD / "modules" / "usb-net" / "cdc_ncm.ko"
                ),
                Candidate(
                    "/data/codex/modules/usb-net/ax88179_178a.ko", "644", "runtime", local=PAYLOAD / "modules" / "usb-net" / "ax88179_178a.ko"
                ),
                Candidate(
                    "/data/codex/modules/usb-net/README.md", "644", "runtime", local=PAYLOAD / "modules" / "usb-net" / "README.md"
                ),
                Candidate("/etc/init.d/rcS.local", "755", "runtime", local=PAYLOAD / "scripts" / "rcS.local"),
            ]
        )
        # The 2.6.31 USB Ethernet modules are dead on a Linux 6.18 hub (the
        # dongle set on mtd5 supplies them): a 6.18 hub does not get them.
        # (The planners that build an inventory without a hub are 2.x models.)
        if getattr(self, "is_kernel6", False):
            candidates = [c for c in candidates if not c.dest.startswith(USB_NET_MODULES_DIR)]
        # The desktop wizard also runs this installer with older, verified
        # payloads that predate the breadcrumb script.
        if (PAYLOAD / "scripts" / "codex_breadcrumb.sh").exists():
            candidates.append(
                Candidate(
                    "/data/codex/codex_breadcrumb.sh",
                    "755",
                    "runtime",
                    local=PAYLOAD / "scripts" / "codex_breadcrumb.sh",
                )
            )
        if not self.args.skip_cloud_suppression:
            candidates.append(
                Candidate(
                    "/opt/luaworks/tasks/connectserver/netservicestarter.lua",
                    "644",
                    "runtime",
                    local=PAYLOAD / "scripts" / "netservicestarter.lua",
                )
            )
        candidates.extend(
            [
                Candidate(
                    "/pkg/codexactivity/codexactivity.lua",
                    "644",
                    "plugin",
                    local=PAYLOAD / "activity" / "codexactivity.lua",
                ),
                Candidate(
                    "/pkg/codexmqtt/codexmqtt.lua", "644", "plugin", local=PAYLOAD / "mqtt" / "codexmqtt.lua"
                ),
                Candidate(
                    "/pkg/haautomation/haautomation.lua",
                    "644",
                    "plugin",
                    local=PAYLOAD / "haautomation" / "haautomation.lua",
                ),
            ]
        )

        # Configuration: generated only in clean mode or when explicitly supplied.
        hub_id_explicit = bool(self.args.hub_id)
        if clean or hub_id_explicit:
            candidates.append(Candidate("/data/codex/hub_id", "644", "config", text=f"{self.hub_id}\n"))
        if clean:
            candidates.append(
                Candidate(
                    "/data/codex/cloud_blocker.conf",
                    "644",
                    "config",
                    text="0\n" if self.args.skip_cloud_suppression else "1\n",
                )
            )
        elif not self.args.skip_cloud_suppression:
            # Without the file, codex_webui and netservicestarter.lua treat the
            # cloud as blocked but the egress guard and the activity writer
            # don't: create it, and keep whatever value is already there.
            candidates.append(
                Candidate("/data/codex/cloud_blocker.conf", "644", "config", text="1\n", condition="if-missing")
            )
        for dest, text in (
            ("/etc/tdeenable", "1\n"),
            ("/pkg/codexactivity/manifest.json", '{"plugin":"codexactivity"}\n'),
            ("/pkg/codexmqtt/manifest.json", '{"plugin":"codexmqtt"}\n'),
            ("/pkg/haautomation/manifest.json", '{"plugin":"haautomation"}\n'),
        ):
            candidates.append(Candidate(dest, "644", "config", text=text, condition="if-missing"))
        # Multiple remotes of one model: only when asked, either way.
        hal_wanted = self.usb_eth or "on" in (self.args.multi_remote, self.two_screen_wanted())
        hal_read = self.read_remote_bytes(HAL_PATH) if hal_wanted else b""
        if self.args.multi_remote == "on":
            # Gates mean the two-screen copy is bound, and it carries multi-remote.
            if not self.running_hal_facts.get("gates") and hashlib.md5(hal_read).hexdigest() != HAL_REMOTES_MD5:
                candidates.append(Candidate(HAL_MULTI_DEST, "755", "binary", blob=patched_hal(hal_read)))
            # else the two-screen hal runs and carries multi-remote; its own
            # copy can only be built from the stock hal (check_two_screen()).
            candidates.append(Candidate(MULTI_REMOTE_CONF, "644", "config", text="1\n"))
        elif self.args.multi_remote == "off":
            # The copy itself goes after a successful install (post_install_wiring).
            candidates.append(Candidate(MULTI_REMOTE_CONF, "644", "config", text="0\n"))
        # Key-only SSH: only when asked, either way.
        if self.args.ssh_key_only in ("on", "off"):
            candidates.append(
                Candidate(SSH_KEY_ONLY_CONF, "644", "config", text=("1\n" if self.args.ssh_key_only == "on" else "0\n"))
            )
        # Two remotes with a screen: only when asked, either way.
        if self.args.two_screen in TWO_SCREEN_SETTINGS:
            candidates.append(Candidate(HAL_REMOTES_DEST, "755", "binary", blob=remotes_hal(hal_read)))
            candidates.append(
                Candidate(TWO_SCREEN_CONF, "644", "config", text=TWO_SCREEN_SETTINGS[self.args.two_screen] + "\n")
            )
            candidates.append(Candidate(HAL_REMOTES_TRIES, "644", "config", text="0\n"))
        elif self.args.two_screen == "off":
            # rcS.local deletes the copy at the next boot.
            candidates.append(Candidate(TWO_SCREEN_CONF, "644", "config", text="0\n"))
        # USB Ethernet (#705); --two-screen on has built the copy already.
        if self.usb_eth and self.args.two_screen not in TWO_SCREEN_SETTINGS:
            try:
                blob = remotes_hal(hal_read)
            except RuntimeError as exc:
                info(f"USB Ethernet is on, but remote sync with Wi-Fi off was not set up: {exc}")
            else:
                candidates.append(Candidate(HAL_REMOTES_DEST, "755", "binary", blob=blob))
                candidates.append(Candidate(HAL_REMOTES_TRIES, "644", "config", text="0\n"))
        # Custom NTP servers: only when asked; an empty file means the defaults.
        if self.args.ntp_servers is not None:
            candidates.append(
                Candidate(NTP_SERVERS_CONF, "644", "config", text="".join(h + "\n" for h in self.args.ntp_servers))
            )
        if clean or self.mqtt_explicit():
            candidates.append(
                Candidate(
                    "/data/codexmqtt/config.json",
                    "600",
                    "config",
                    text=self.build_mqtt_config(),
                    sensitive=True,
                )
            )

        # codex_webui is always the final replacement.
        candidates.append(Candidate(WEBUI_DEST, "755", "binary", local=PAYLOAD / "bin" / "codex_webui"))

        for cand in candidates:
            cand.prepare()
        self.candidates = candidates

    def dropbear_bytes(self) -> bytes:
        """The pinned Dropbear, fetched once, in memory, and never written here."""
        if getattr(self, "_dropbear_bytes", None) is None:
            tag = self.args.dropbear_release or dropbear_source.tag_for_version(
                dropbear_source.version_from_installer(__file__)
            )
            try:
                self._dropbear_bytes, source = dropbear_source.load(
                    local_path=self.args.dropbearmulti or None, tag=tag
                )
            except dropbear_source.DropbearSourceError as exc:
                raise RuntimeError(str(exc)) from exc
            info(f"Dropbear: {source} (SHA-256 verified)")
        return self._dropbear_bytes

    # ------------------------------------------------------------ discovery

    def file_status(self, paths: list[str]) -> dict[str, dict[str, str]]:
        code, out, err = self.run_remote_rc(file_status_command(paths), timeout=180)
        if code != 0:
            self.fail_validation(f"file-status probe failed (exit {code}): {err.strip()}")
        try:
            return parse_file_status(paths, out)
        except RuntimeError as exc:
            self.fail_validation(str(exc))
        raise AssertionError("unreachable")

    def scan_harmony_ng(self) -> None:
        """Find what Harmony-NG left on the hub (read-only) and say so in plain
        words. Stops, changing nothing, when Harmony-NG still runs or has the
        hub's own programs switched off, or when /usr/sbin/dropbear is a link."""
        out = self.run_remote(HARMONY_NG_SCAN, timeout=60, quiet=True)
        found: list[tuple[str, str, str]] = []
        for line in out.splitlines():
            m = re.match(r"^(ng_[a-z_]+) path=(\S+)(?: target=(.*))?$", line.strip())
            if m:
                found.append((m.group(1), m.group(2), (m.group(3) or "").strip()))
        self.harmony_ng_found = found
        self.harmony_ng_remove = {}
        if not found:
            return
        step("Checking for Harmony-NG leftovers")
        info("This hub has files Harmony-NG leaves behind:")
        notes = {
            "ng_file": "a Harmony-NG file; harmless, left as it is",
            "ng_dir": "a Harmony-NG folder; harmless, left as it is",
            "ng_wrapper": "Harmony-NG's SSH start script; this install replaces it with Melodious's (backed up first)",
            "ng_blank_password": "root has an empty password (Harmony-NG's root tool clears it). Dropbear refuses empty passwords; see docs/SECURITY.md",
        }
        stop: list[str] = []
        for kind, path, target in found:
            kv(f"harmony_ng kind={kind[3:]} path={path}" + (f" target={target}" if target else ""))
            if kind == "ng_link" and path in HARMONY_NG_REMOVABLE_LINKS:
                if not HARMONY_NG_LINK_TARGET_RE.match(target):
                    stop.append(f"{path} is a link this installer can't read. Remove it yourself (rm {path}), then run this again.")
                    continue
                self.harmony_ng_remove[path] = target
                info(f"  {path}: a link to {target}. It blocks this install, so it is backed up, then removed.")
            elif kind == "ng_link" and path == "/usr/sbin/dropbear":
                stop.append(
                    f"/usr/sbin/dropbear is a link to {target or 'another file'}, not a file. The hub starts SSH "
                    "through it at boot, so this installer won't remove it. Run the Melodious root tool again "
                    "(it writes that path as a file), then run this again."
                )
            elif kind == "ng_link":
                info(f"  {path}: a link to {target}; harmless, left as it is")
            elif kind == "ng_noexec":
                stop.append(
                    f"{path} can't run: Harmony-NG switches the hub's own programs off, and Melodious needs them. "
                    f"Use Harmony-NG's revert to stock, or run this on the hub: {HARMONY_NG_CHMOD_FIX}"
                )
            elif kind == "ng_running":
                stop.append(
                    "Harmony-NG is still installed: /etc/init.d/rcS.local starts /data/harmony/init.sh. "
                    "Use Harmony-NG's revert to stock first, then run this again."
                )
            else:
                info(f"  {path}: {notes.get(kind, 'harmless, left as it is')}")
        if stop:
            for reason in stop:
                info(f"  STOP: {reason}")
            self.fail_validation("Harmony-NG leftovers need a manual step first (nothing was changed): " + " ".join(stop))
        if self.harmony_ng_remove and self.args.preflight_only:
            info("Preflight only: nothing is removed now; a real run backs the link up and removes it first.")

    def clean_harmony_ng(self) -> None:
        """Back up, then remove, the Harmony-NG links that block this install."""
        if not self.harmony_ng_remove:
            return
        step("Backing up and removing Harmony-NG leftovers that block the install")
        code, out, err = self.run_remote_rc(harmony_ng_remove_command(self.harmony_ng_remove), timeout=60)
        backup = next((l[len("backup="):] for l in out.splitlines() if l.startswith("backup=")), "")
        kept = [l[len("kept="):] for l in out.splitlines() if l.startswith("kept=")]
        if code != 0 or not backup.startswith(HARMONY_NG_BACKUP_PREFIX) or kept:
            why = err.strip() or ("still there: " + ", ".join(kept) if kept else "no backup was written")
            self.fail_validation(
                "couldn't back up and remove the Harmony-NG link(s) "
                + ", ".join(sorted(self.harmony_ng_remove))
                + f" ({why}). Remove them yourself (rm "
                + " ".join(sorted(self.harmony_ng_remove))
                + "), then run this again."
            )
        self.harmony_ng_backup = backup
        for path, target in sorted(self.harmony_ng_remove.items()):
            kv(f"harmony_ng_removed path={path} target={target} backup={backup}")
            info(f"removed {path} (a link to {target}); backup and restore.sh in {backup}")

    def probe_destinations(self) -> None:
        step("Probing destination state (BusyBox ls -l / md5sum)")
        dests = [c.dest for c in self.candidates]
        dests += [p for p in HANDOFF_REQUIRED_PATHS + [ROOT_TOOL_DROPBEAR, HAL_MULTI_DEST] if p not in dests]
        # Interrupted installs leave <dest>.codex-new/.codex-rb behind; probe
        # them (exact installer-owned paths only) so cleanup can find them.
        self.temp_probe_paths = [d + suffix for d in dests for suffix in (NEW_SUFFIX, RESTORE_SUFFIX)]
        self.probe = self.file_status(dests + self.temp_probe_paths)
        if self.args.preflight_only:
            # A real run removes these first: plan them as the absent paths they will be.
            for path in self.harmony_ng_remove:
                if self.probe.get(path, {}).get("kind") == "symlink":
                    self.probe[path] = {"path": path, "kind": "absent", "size": "0", "mode": "", "md5": ""}
        for cand in self.candidates:
            if self.probe[cand.dest]["kind"] in ("symlink", "other"):
                self.fail_validation(
                    f"destination {cand.dest} is a {self.probe[cand.dest]['kind']}, not a regular file"
                )
        for path in self.temp_probe_paths:
            if self.probe[path]["kind"] in ("symlink", "other"):
                what = "symlink" if self.probe[path]["kind"] == "symlink" else "folder or special file"
                self.fail_validation(
                    f"temporary path {path} is a {what}, not a regular file; it was left as it is and nothing "
                    "was installed. Check what it is and remove it yourself, then run this again."
                )
        for dest in dests:
            copy = dest + RESTORE_SUFFIX
            if self.probe[copy]["kind"] == "regular" and self.probe[dest]["kind"] != "regular":
                # An interrupted rollback can leave the original only here, so
                # it is not cleanup's to remove or count.
                self.temp_probe_paths.remove(copy)
                info(f"kept {copy}: there is no regular file at {dest}, so this may be the only copy of the original")

    def fail_validation(self, reason: str) -> None:
        self.verdict = VERDICT_VALIDATION
        self.verdict_reasons.append(reason)
        raise RuntimeError(reason)

    def resolve_hub_id(self) -> None:
        hub_id = self.args.hub_id or ""
        source = "explicit" if hub_id else ""
        existing = self.run_remote("cat /data/codex/hub_id 2>/dev/null || true", timeout=30).strip()
        if not existing and not self.args.clean_install:
            # A hub without /data/codex/hub_id has no configuration of ours to
            # preserve, so the first install writes it, as --clean-install does.
            self.args.clean_install = True
            self.first_install = True
            info("first install: the hub has no /data/codex/hub_id yet, so this run writes the configuration (as --clean-install)")
        if not hub_id:
            if existing:
                hub_id = existing
                source = "hub"
                info(f"hub id from existing /data/codex/hub_id: {hub_id}")
            else:
                saved = resolve_saved_hub_id(self.args.hub_host)
                if saved:
                    hub_id, saved_path = saved
                    source = "saved"
                    info(f"hub id from root-tool handoff: {hub_id} ({saved_path})")
        if not valid_hub_id(hub_id):
            if hub_id:
                raise RuntimeError(f"Invalid Hub ID {hub_id!r}. Re-run the root tool or pass --hub-id with the numeric value.")
            raise RuntimeError(
                "Hub ID is required. Re-run the root tool so it writes the handoff file, "
                "or pass --hub-id with the numeric value printed as hub_id=..."
            )
        # Never write another hub's ID to this hub (#428): the ID has to be
        # this hub's own, and it cannot already belong to a hub we know about.
        # The hub's own report wins over a stale known_hubs address (DHCP).
        reported = extract_reported_hub_ids(self.run_remote(hub_reported_hub_id_command(), timeout=30))
        if reported:
            info(f"hub reports its own id: {', '.join(reported)}")
        known_hubs = known_hubs_by_host()
        reason = verify_hub_id_for_target(
            hub_id=hub_id,
            hub_host=self.args.hub_host,
            source=source,
            reported_ids=reported,
            known_hubs=known_hubs,
        )
        if reason:
            self.fail_validation(reason)
        if hub_id in reported and not self.args.preflight_only:
            update_known_hubs_for_reported_hub_id(
                hub_host=self.args.hub_host,
                hub_id=hub_id,
                known_hubs=known_hubs,
            )
        self.hub_id = hub_id
        info(f"using hub id {hub_id}")

    def apply_upgrade_gates(self) -> None:
        """Decide replace/create/preserve/unchanged per candidate from probe state."""
        for cand in self.candidates:
            state = self.probe.get(cand.dest, {})
            exists = state.get("kind") == "regular"
            if cand.condition == "if-missing" and exists and not self.args.clean_install:
                cand.action = "preserve"
            elif exists and state.get("mode") == cand.mode and hub_copy_current(cand.dest, state.get("md5", ""), cand.md5):
                cand.action = "unchanged"
            elif exists:
                cand.action = "replace"
            else:
                cand.action = "create"
        # Upgrade mode: hub_id must exist or be explicitly supplied.
        hub_state = self.probe.get("/data/codex/hub_id", {})
        if not self.args.clean_install and hub_state.get("kind") != "regular" and not any(
            c.dest == "/data/codex/hub_id" for c in self.candidates
        ):
            self.verdict = VERDICT_CONFIG_UNCERTAIN
            self.verdict_reasons.append(
                "upgrade mode: /data/codex/hub_id missing and no explicit --hub-id supplied"
            )

    def plan_dropbear_link(self) -> None:
        """Reuse harmony-hub-root's dropbearmulti when it is the same build
        as ours, or another build of the same Dropbear (DROPBEAR_BUILDS)."""
        source = self.probe.get(ROOT_TOOL_DROPBEAR, {})
        md5 = source.get("md5", "")
        for cand in self.candidates:
            if (
                cand.dest == DROPBEAR_DEST
                and cand.action in ("replace", "create")
                and source.get("kind") == "regular"
                and hub_copy_current(cand.dest, md5, cand.md5)
            ):
                cand.link_source = ROOT_TOOL_DROPBEAR
                cand.link_md5 = md5
                cand.link_bytes = int(source["size"])

    def scan_root_tool_leftovers(self) -> None:
        out = self.run_remote(ROOT_TOOL_SCAN, timeout=60, quiet=True)
        self.root_tool_stages = []
        self.dropbear_copies = {}
        self.dropbear_links = {}
        for line in out.splitlines():
            line = line.strip()
            stage = re.match(r"^root_tool_stage bytes=(\d+) files=(\d+) path=(\S+)$", line)
            if stage and ROOT_TOOL_STAGE_RE.match(stage.group(3)):
                self.root_tool_stages.append(
                    {"path": stage.group(3), "bytes": int(stage.group(1)), "files": int(stage.group(2))}
                )
                continue
            copy = re.match(r"^dropbear_copy inode=(\d+) links=(\d+) path=(\S+)$", line)
            if copy and copy.group(3) in (ROOT_TOOL_DROPBEAR, DROPBEAR_DEST):
                self.dropbear_copies[copy.group(3)] = copy.group(1)
                self.dropbear_links[copy.group(3)] = int(copy.group(2))

    def scan_extender_package(self) -> None:
        """Measure /pkg/moosehead. Read-only: nothing here or later removes it."""
        self.moosehead_bytes = None
        self.moosehead_files = 0
        code, out, _err = self.run_remote_rc(EXTENDER_SCAN, timeout=60)
        if code != 0:
            return
        for line in out.splitlines():
            found = re.match(r"^extender_package bytes=(\d+) files=(\d+) path=(\S+)$", line.strip())
            if found and found.group(3) == EXTENDER_PACKAGE:
                self.moosehead_bytes = int(found.group(1))
                self.moosehead_files = int(found.group(2))

    def scan_held_open(self) -> None:
        """Which destinations a running process has open (HELD_OPEN_SCAN).

        Read-only. A scan that cannot answer leaves the set empty, which is
        the old behaviour; the install still measures free flash before every
        file and its rollback no longer depends on it (see restore_item).
        """
        self.held_open_paths = set()
        code, out, _err = self.run_remote_rc(HELD_OPEN_SCAN, timeout=60)
        if code != 0:
            return
        dests = {c.dest for c in self.candidates}
        for line in out.splitlines():
            found = HELD_OPEN_LINE_RE.match(line.strip())
            if found and found.group(1) in dests:
                self.held_open_paths.add(found.group(1))
        for dest in sorted(self.held_open_paths):
            kv(f"held_open dest={dest}")

    def scan_legacy_cleanup(self) -> None:
        """Positively identify every dead-data class. Read-only.

        Root-tool stages come from scan_root_tool_leftovers(); here: stale
        binaries (hub MANIFEST.txt + still-matching MD5, no longer shipped),
        backup generations past BACKUP_KEEP, incomplete handoffs, and
        .codex-new/.codex-rb temp files next to installer destinations.
        """
        self.legacy_items = []
        for stage in self.root_tool_stages:
            self.legacy_items.append({"class": "root_tool_stage", "path": str(stage["path"]),
                                      "bytes": int(stage["bytes"]), "files": int(stage["files"])})
        if self.root_tool_dropbear_removable():
            self.legacy_items.append({"class": "root_tool_dropbear", "path": ROOT_TOOL_DROPBEAR,
                                      "bytes": int(self.probe[ROOT_TOOL_DROPBEAR]["size"]), "files": 1})
        # Stale binaries: in the hub's own MANIFEST.txt, not in ours, same MD5.
        out = self.run_remote(BIN_DIR_SCAN, timeout=60, quiet=True)
        bin_files: dict[str, int] = {}
        old_manifest: dict[str, str] = {}
        bin_md5: dict[str, str] = {}
        for line in out.splitlines():
            line = line.strip()
            m = re.match(r"^bin_file bytes=(\d+) name=(\S+)$", line)
            if m:
                bin_files[m.group(2)] = int(m.group(1))
                continue
            m = re.match(r"^old_manifest md5=([0-9a-f]{32}) name=(\S+)$", line)
            if m:
                old_manifest[m.group(2)] = m.group(1)
                continue
            m = MD5_LINE_RE.match(line)
            if m and m.group(2).startswith(BIN_DIR + "/"):
                bin_md5[m.group(2)[len(BIN_DIR) + 1:]] = m.group(1)
        current = set(bin_manifest_names())
        dests = {c.dest for c in self.candidates}
        for name, size in sorted(bin_files.items()):
            path = f"{BIN_DIR}/{name}"
            if (name in old_manifest and name not in current and name not in MANAGED_BIN_FILES
                    and path not in dests and bin_md5.get(name) == old_manifest[name]):
                self.legacy_items.append({"class": "stale_binary", "path": path, "bytes": size, "files": 1})
        # Backup generations: aggregate BACKUP_SCAN files per generation dir.
        out = self.run_remote(BACKUP_SCAN, timeout=60, quiet=True)
        gens: dict[str, dict[str, int]] = {}
        for line in out.splitlines():
            m = re.match(r"^backup_file bytes=(\d+) path=(\S+)$", line.strip())
            if not m:
                continue
            path, size = m.group(2), int(m.group(1))
            root = next((r for r in BACKUP_ROOTS if path.startswith(r + "/")), None)
            if root is None:
                continue
            gen = root + "/" + path[len(root) + 1:].split("/", 1)[0]
            entry = gens.setdefault(gen, {"bytes": 0, "files": 0})
            entry["bytes"] += size
            entry["files"] += 1
        by_kind: dict[tuple[str, str], list[str]] = {}
        for gen in sorted(gens):
            name = gen.rsplit("/", 1)[-1]
            if INCOMPLETE_HANDOFF_RE.match(gen):
                self.legacy_items.append({"class": "install_temp", "path": gen, **gens[gen]})
            elif HANDOFF_DIR_RE.match(gen):
                by_kind.setdefault((HANDOFF_ROOT, "handoff"), []).append(gen)
            elif gen.startswith(RESOURCE_BACKUP_ROOT + "/") and RESOURCE_GEN_RE.match(name):
                by_kind.setdefault((RESOURCE_BACKUP_ROOT, "resource"), []).append(gen)
            elif gen.startswith(RESOURCE_BACKUP_ROOT + "/") and SETTINGS_GEN_RE.match(name):
                by_kind.setdefault((RESOURCE_BACKUP_ROOT, "settings"), []).append(gen)
            # update-backups generations are counted only, never removed:
            # nothing here positively identifies their contents as dead.
        self.backup_gens_by_kind = {
            kind: [(gen, gens[gen]["bytes"], gens[gen]["files"]) for gen in sorted(group)]
            for (_root, kind), group in by_kind.items()
        }
        for group in by_kind.values():
            for gen in sorted(group)[: max(0, len(group) - BACKUP_KEEP)]:
                self.legacy_items.append({"class": "old_backup", "path": gen, **gens[gen]})
        # Temp files from interrupted installs, at exact probed paths.
        for path in self.temp_probe_paths:
            state = self.probe.get(path, {})
            if state.get("kind") == "regular":
                self.legacy_items.append({"class": "install_temp", "path": path,
                                          "bytes": int(state.get("size", "0")), "files": 1})

    def legacy_credit(self) -> int:
        """Estimated flash removing every legacy item would free."""
        credit = 0
        for item in self.legacy_items:
            if item["class"] == "root_tool_stage":
                credit += int(item["bytes"]) * 3 // 5  # base64 chunks, as leftover_credit()
            elif item["class"] == "root_tool_dropbear":
                credit += self.leftover_credit() - sum(
                    int(s["bytes"]) * 3 // 5 for s in self.root_tool_stages)
            elif item["class"] == "old_backup":
                # Measured Hub 1 jffs2 recovery for JSON backups is ~14.5-17.5%.
                credit += int(item["bytes"]) // 8
            else:
                credit += int(item["bytes"]) * 3 // 5
        return credit

    def prune_to_one_items(self) -> list[dict[str, object]]:
        """Backup generations beyond the newest one per kind (low-flash only)."""
        items: list[dict[str, object]] = []
        for gens in self.backup_gens_by_kind.values():
            for path, size, files in gens[: max(0, len(gens) - LOW_FLASH_KEEP)]:
                items.append({"class": "old_backup", "path": path, "bytes": size, "files": files})
        return items

    def prune_to_one_credit(self) -> int:
        """Estimated flash pruning backups to the newest generation frees.

        Same conservative one-eighth-of-raw estimate as legacy_credit() for
        old_backup; excludes paths already counted by legacy_credit(). A real
        run re-measures flash after removing them.
        """
        legacy_paths = {str(i["path"]) for i in self.legacy_items}
        return sum(
            int(i["bytes"]) // 8
            for i in self.prune_to_one_items()
            if str(i["path"]) not in legacy_paths
        )

    def prune_backups_to_one(self) -> int:
        """Remove every backup generation but the newest of each kind.

        Low-flash only (#411): the planner asks for this when the sequential
        install fits only with the space it frees. The newest generation of
        each kind stays. Removal goes through clean_legacy_data, so every
        path is positively identified (assert_removable) and logged.
        """
        items = self.prune_to_one_items()
        if not items:
            return 0
        info(
            "Free flash is short for this install: keeping only the newest "
            "backup generation of each kind (older generations are removed "
            "below; download a backup from the web UI first if you need one)."
        )
        self.pruned_to_one = True
        saved = self.legacy_items
        self.legacy_items = items
        try:
            removed = self.clean_legacy_data(
                "Removing older backup generations (keeping the newest of each kind)"
            )
        finally:
            # clean_legacy_data rescanned; legacy_items is current again.
            if self.legacy_items is items:
                self.legacy_items = saved
        self.handoff_dirs = [p for p, _s, _f in self.backup_gens_by_kind.get("handoff", [])]
        return removed

    def clean_legacy_data(self, title: str = "Removing dead legacy data (automatic cleanup)") -> int:
        """Remove every positively identified dead-data item; log each one.

        Returns the raw bytes removed. Not rolled back: nothing live reads
        these paths. Refuses (assert_removable) anything outside the classes.
        """
        step(title)
        removed_bytes = 0
        for item in list(self.legacy_items):
            path, kind = str(item["path"]), str(item["class"])
            assert_removable(path, kind, [p for p in self.temp_probe_paths if self.probe[p]["kind"] == "regular"])
            if kind == "root_tool_dropbear":
                code, out, _err = self.run_remote_rc(ROOT_TOOL_DROPBEAR_REMOVE, timeout=30)
                if code == 0 and out.strip() == "removed":
                    kv(f"removed_legacy class=root_tool_dropbear bytes={item['bytes']} files=1 path={path}")
                    kv(f"removed_leftover={path}")
                    removed_bytes += int(item["bytes"])
                else:
                    info(f"kept {path}: SSH doesn't run the installed Dropbear yet")
                continue
            cmd = f"rm -rf {remote_quote(path)}" if kind in ("root_tool_stage", "old_backup") or INCOMPLETE_HANDOFF_RE.match(path) else f"rm -f {remote_quote(path)}"
            if path in self.temp_probe_paths:
                cmd = clear_temp_command(path)
            code, _out, err = self.run_remote_rc(cmd, timeout=120)
            if code != 0:
                if path in self.temp_probe_paths:
                    raise RuntimeError(f"could not remove {path} ({err.strip()}); nothing was installed")
                info(f"warning: could not remove {path}: {err.strip()}")
                continue
            kv(f"removed_legacy class={kind} bytes={item['bytes']} files={item['files']} path={path}")
            if kind == "root_tool_stage":
                kv(f"removed_leftover={path}")
            info(f"removed {path} ({kind}, {kib(int(item['bytes']))})")
            removed_bytes += int(item["bytes"])
        if removed_bytes:
            kv(f"legacy_cleanup_removed_bytes={removed_bytes}")
            info(f"Dead legacy data removed: {kib(removed_bytes)} in {len(self.legacy_items)} item(s).")
        else:
            info("No dead legacy data to remove.")
        self.scan_root_tool_leftovers()
        self.scan_legacy_cleanup()
        self.measure_flash()
        if self.flash_avail is not None:
            kv(f"flash_free_after_cleanup_bytes={self.flash_avail}")
            info(f"Flash free after cleanup: {kib(self.flash_avail)}.")
        return removed_bytes

    def root_tool_dropbear_removable(self) -> bool:
        """True when the root tool's Dropbear is a separate copy that SSH no
        longer uses and phase 1 won't link."""
        # Separate means its only name: with a second link (ours, or anything
        # else), removing it frees nothing. Inode numbers can't tell: the hub's
        # unionfs numbers each path afresh after a reboot.
        separate = self.dropbear_links.get(ROOT_TOOL_DROPBEAR) == 1
        # And only while ours is a working Dropbear: never trade the root
        # tool's copy for a damaged one.
        ours_ok = self.probe.get(DROPBEAR_DEST, {}).get("md5") in DROPBEAR_BUILDS
        wrapper = next((c for c in self.candidates if c.dest == "/usr/sbin/dropbear"), None)
        return bool(
            DROPBEAR_DEST in self.dropbear_copies
            and separate
            and ours_ok
            and wrapper is not None
            and self.probe.get("/usr/sbin/dropbear", {}).get("md5") == wrapper.md5
            and not any(c.link_source == ROOT_TOOL_DROPBEAR for c in self.candidates)
        )

    def leftover_credit(self) -> int:
        """Flash the removable root-tool leftovers are estimated to free."""
        # Base64 chunks compress to about two thirds; count three fifths.
        credit = sum(int(s["bytes"]) * 3 // 5 for s in self.root_tool_stages)
        if self.root_tool_dropbear_removable():
            dropbear = next((c for c in self.candidates if c.dest == DROPBEAR_DEST), None)
            if dropbear is not None and dropbear.bytes:
                # Ours scaled down to a smaller root-tool copy, never up: the
                # other build of 2025.89 is ours plus a .pdr section that
                # compresses to a fraction of its size, so scaling by size
                # would over-credit it. Errs low: safe.
                size = int(self.probe.get(ROOT_TOOL_DROPBEAR, {}).get("size", dropbear.bytes))
                credit += dropbear.flash_bytes * min(size, dropbear.bytes) // dropbear.bytes
        return credit

    def active_candidates(self) -> list[Candidate]:
        if self.current_batch is not None:
            return self.current_batch
        return [c for c in self.candidates if c.action in ("replace", "create")]

    def ram_status(self) -> None:
        """Usable RAM from /proc/meminfo, read BEFORE anything is uploaded.

        The hub kernel has no MemAvailable, so credit what the kernel reclaims
        for tmpfs on demand: inactive file cache and reclaimable slab. It is
        read before staging (#453): afterwards the staged files' own tmpfs
        pages are counted as reclaimable file cache when they are not.
        """
        out = self.run_remote("cat /proc/meminfo", timeout=30, quiet=True)
        fields = dict(re.findall(r"^(\S+):\s+(\d+) kB$", out, re.M))
        if "MemFree" not in fields:
            self.fail_validation("could not read MemFree from /proc/meminfo")
        kb = sum(int(fields.get(name, 0)) for name in ("MemFree", "Inactive(file)", "SReclaimable"))
        self.ram_free_bytes = kb * 1024

    def batch_costs(self, cands: list[Candidate]) -> tuple[int, int, int]:
        """(staged bytes, rollback bytes, flash bytes on /cache) for a set of files."""
        staged = sum(c.bytes for c in cands)
        rollback = 0
        cache = 0
        for cand in cands:
            old = int(self.probe.get(cand.dest, {}).get("size", "0"))
            if cand.action == "replace":
                rollback += old
                cache += cand.flash_bytes * old // max(cand.bytes, 1)
            if not cand.link_source:
                cache += cand.flash_bytes
        return staged, rollback, cache

    def plan_placement(self) -> None:
        """Where the candidates and the rollback copies are staged (#453):
        capacity_placement() decides, the same planner as the other two
        installers. A file that fits nowhere is refused here, before
        anything is written."""
        active = self.active_candidates()
        self.batches = []
        self.batch_placements = []
        self.placement_shortfall = 0
        self.placement_reason = ""
        self.stage_placement = "ram"
        if not active:
            return
        costs = [self.batch_costs([cand]) for cand in active]
        batches, refused = capacity_placement(costs, self.ram_free_bytes, self.cache_avail)
        if refused is not None:
            cand = active[refused]
            s1, r1, c1 = costs[refused]
            ram_need = s1 + r1 + HANDOFF_BUDGET_BYTES + RAM_MARGIN_BYTES
            cache_need = c1 + HANDOFF_BUDGET_BYTES + flash_margin(c1 + HANDOFF_BUDGET_BYTES)
            self.placement_shortfall = max(1, ram_need - self.ram_free_bytes)
            cache_free = self.cache_avail if self.cache_avail is not None else "unknown"
            floor = ""
            if self.cache_avail is not None and self.ram_free_bytes < CACHE_STAGE_RAM_FLOOR_BYTES:
                floor = f"; even a /cache stage needs {CACHE_STAGE_RAM_FLOOR_BYTES} bytes of RAM left for the install"
            self.placement_reason = (
                f"{cand.dest} alone needs {ram_need} bytes of RAM ({s1} staged + {r1} rollback + "
                f"{HANDOFF_BUDGET_BYTES} handoff + {RAM_MARGIN_BYTES} margin; {self.ram_free_bytes} usable) "
                f"or {cache_need} bytes of /cache flash ({cache_free} free){floor}"
            )
            return
        self.batches = [[active[i] for i in idx] for idx, _where in batches]
        self.batch_placements = [where for _idx, where in batches]
        self.stage_placement = self.batch_placements[0]

    def build_plans(self) -> None:
        step("Planning changed destinations")
        self.forward_total = 0
        self.rollback_total = 0
        # Only the files that change are uploaded (#453): an unchanged
        # candidate never takes a byte of the hub's RAM.
        self.staged_total = sum(c.bytes for c in self.active_candidates())
        copies = 0
        self.flash_released = 0
        for cand in self.candidates:
            state = self.probe.get(cand.dest, {})
            if cand.action in ("replace", "create"):
                self.forward_total += cand.bytes
                if not cand.link_source:
                    copies += cand.flash_bytes
            if cand.action == "replace":
                old = int(state.get("size", "0"))
                self.rollback_total += old
                # The replaced original's flash comes back after the rename;
                # assume it compressed like its replacement.
                self.flash_released += cand.flash_bytes * old // max(cand.bytes, 1)
            kv(
                f"destination dest={cand.dest} exists={1 if state.get('kind') == 'regular' else 0} "
                f"action={cand.action} bytes={cand.bytes} mode={cand.mode}"
                + (f" link={cand.link_source}" if cand.link_source else "")
            )
        # Staged candidates already occupy RAM; rollback copies are added next.
        self.ram_required_bytes = self.rollback_total + RAM_MARGIN_BYTES
        # Phase 1 writes every new copy before any original goes, after the
        # handoff backup: text the installer hasn't read, assumed to halve.
        handoff = self.handoff_estimate // 2 + 1024 if self.active_candidates() else 0
        self.copies_flash = copies
        self.flash_written = copies + handoff
        self.flash_required = self.flash_written + (flash_margin(copies) if copies else 0)
        self.plan_install(copies, handoff)

    def _sequential_steps(self) -> list[tuple[Candidate, int, int, bool]]:
        """(candidate, new-copy flash, old-copy flash, held open) per changed
        file, in install order (codex_webui last). A hard-linked copy costs
        no flash; the replaced original's flash is the same scaled estimate
        build_plans uses for flash_released. `held open` is a replaced file
        a running process has open: its old copy keeps that flash after the
        rename, until the process stops (tier 2 stops it and empties the
        file, which is why tier 2 still gets the credit)."""
        steps: list[tuple[Candidate, int, int, bool]] = []
        for cand in self.active_candidates():
            new_cost = 0 if cand.link_source else cand.flash_bytes
            old_flash = 0
            if cand.action == "replace":
                old = int(self.probe.get(cand.dest, {}).get("size", "0"))
                old_flash = cand.flash_bytes * old // max(cand.bytes, 1)
            held = cand.action == "replace" and cand.dest in self.held_open_paths
            steps.append((cand, new_cost, old_flash, held))
        return steps

    def _plan_sequential(self, avail_at_start: int) -> tuple[bool, list[str], int]:
        """Greedy tier assignment for the one-file-at-a-time install.

        Tier 1 writes <dest>.codex-new beside the live file, verifies it,
        then renames it over: free flash must cover the whole new copy plus
        margin at that step. Tier 2 (replaces only) frees the old copy
        first, because its verified rollback copy is already in RAM: free
        flash must cover only the growth plus margin. After each step the
        replaced original's flash is reclaimable (jffs2 counts dirty space
        as available), so the cursor moves by old - new.

        Returns (fits, tier2 dests, required start avail). Tiers are always
        assigned (best effort), so a --skip-flash-check run has a tier for
        every file even when the plan does not fit.

        This is the forecast the preflight verdict is made from. The
        install itself measures free flash again before every file
        (install_files_sequentially) and picks the tier from that. A
        replaced file a running process has open (held open) keeps its old
        copy's flash after a tier-1 rename, until that process stops: the
        forecast gives that step no credit, as the measured figure will
        not. Tier 2 stops the process and empties the file, so it does get
        the credit. (rc4 hub-VM gate: crediting those files at tier 1 made
        a 737 KB hub look as if the install ended with room to spare, and
        the last file ran out of flash 17 steps later.)
        """
        steps = self._sequential_steps()
        fits, idx, required = sequential_flash_plan(
            [(new_cost, old_flash, held, cand.action == "replace", held_binary(cand.dest))
             for cand, new_cost, old_flash, held in steps],
            avail_at_start,
        )
        return fits, [steps[i][0].dest for i in idx], required

    def plan_install(self, copies: int, handoff_flash: int) -> None:
        """Choose the install execution for the measured free flash.

        Preference order, cheapest change first: the two-phase commit as
        before; then one file at a time with the handoff backup still on
        flash; then one at a time with the handoff in RAM during the
        install; then the same with older backup generations pruned to
        the newest one per kind (estimated here, actually removed and
        re-measured by a real run before it installs). With no measured
        flash the two-phase commit stays, exactly as before.
        """
        self.install_mode = "two-phase"
        self.handoff_on_flash = True
        self.tier2_dests = []
        self.plan_fits = True
        self.plan_prune_credit = 0
        self.plan_needs_prune = False
        self.flash_shortfall_bytes = 0
        if self.flash_avail is None or not self.active_candidates():
            return
        credit = self.legacy_credit()
        avail = self.flash_avail
        if avail + credit >= self.flash_required:
            return
        fits, tier2, req = self._plan_sequential(avail + credit - handoff_flash)
        if fits:
            self.install_mode = "sequential"
            self.tier2_dests = tier2
            self.flash_required = req + handoff_flash
            self.flash_written = copies + handoff_flash
            return
        fits, tier2, req = self._plan_sequential(avail + credit)
        if fits:
            self.install_mode = "sequential"
            self.handoff_on_flash = False
            self.tier2_dests = tier2
            self.flash_required = req
            self.flash_written = copies
            return
        prune_credit = self.prune_to_one_credit()
        fits, tier2, req = self._plan_sequential(avail + credit + prune_credit)
        self.install_mode = "sequential"
        self.handoff_on_flash = False
        self.tier2_dests = tier2
        self.flash_required = req
        self.flash_written = copies
        self.plan_prune_credit = prune_credit
        if fits:
            self.plan_needs_prune = prune_credit > 0
        else:
            self.plan_fits = False
            self.flash_shortfall_bytes = max(0, req - (avail + credit + prune_credit))

    def flash_after(self) -> int:
        """Estimated free flash once the install (and any opted-in cleanup) is done."""
        credit = self.legacy_credit()
        return max(0, (self.flash_avail or 0) + credit - self.flash_written + self.flash_released)

    def flash_shortfall(self, credit: int = 0) -> int:
        """Bytes of flash missing for the chosen plan; 0 when it fits or
        free flash could not be measured. The planner already counted the
        automatic-cleanup credit (and any planned prune-to-one credit), so
        `credit` is accepted for call-site compatibility and not re-added."""
        if self.flash_avail is None:
            return 0
        return 0 if self.plan_fits else max(1, self.flash_shortfall_bytes)

    def update_flash_need(self) -> int:
        """Free flash a later codex_webui update needs: updates install one
        file at a time, freeing the old copy first when the new one alone
        does not fit, so only the growth over the copy on the hub now plus
        the margin is needed."""
        webui = next(c for c in self.candidates if c.dest == WEBUI_DEST)
        old = int(self.probe.get(WEBUI_DEST, {}).get("size", "0"))
        old_flash = webui.flash_bytes * old // max(webui.bytes, 1)
        return max(0, webui.flash_bytes - old_flash) + flash_margin(webui.flash_bytes)

    def count_backup_generations(self) -> None:
        # Trailing `:` pins the exit to 0: with the last root present but
        # empty the loop otherwise exits 1 and run_remote() fails the install.
        cmd = (
            "for d in /data/codex-backups /data/codex/resource-backups /data/codex/update-backups; do "
            '[ -d "$d" ] || continue; for n in "$d"/*; do [ -e "$n" ] && echo "$n"; done; done; :'
        )
        out = self.run_remote(cmd, timeout=30, quiet=True)
        stamp_re = re.compile(r"^\d{8}-\d{6}$")
        for line in out.splitlines():
            path = line.strip()
            name = path.rsplit("/", 1)[-1]
            if name.startswith("webui-handoff-") and stamp_re.match(name[len("webui-handoff-"):]):
                self.generations["handoff"] += 1
                if path == f"{HANDOFF_ROOT}/{name}":
                    self.handoff_dirs.append(path)
            elif name.startswith("settings_") and re.match(r"^\d{8}_\d{6}$", name[len("settings_"):]):
                self.generations["settings"] += 1
            elif re.match(r"^\d{8}_\d{6}$", name):
                self.generations["resource"] += 1
            elif name.isdigit():
                self.generations["update"] += 1

    def compute_handoff_estimate(self) -> None:
        self.handoff_estimate = sum(
            int(state.get("size", "0"))
            for path, state in self.probe.items()
            if path in HANDOFF_REQUIRED_PATHS and state.get("kind") == "regular"
        )

    def decide_verdict(self) -> None:
        if self.verdict == VERDICT_CONFIG_UNCERTAIN:
            return
        credit = self.legacy_credit()
        if self.placement_shortfall or not self.batches:
            if self.active_candidates():
                self.verdict = VERDICT_ROLLBACK_CAPACITY
                self.verdict_reasons.append(
                    self.placement_reason
                    or f"free RAM {self.ram_free_bytes} < rollback copies + margin {self.ram_required_bytes}"
                )
                return
        if self.flash_avail is None and self.active_candidates() and not self.args.skip_flash_check:
            # rc3 virtual test, finding 4: a probe that can't answer is not a
            # measurement. Guessing "allowed" is how a full hub ran out of
            # flash mid-install, so refuse instead, and say why.
            self.verdict = VERDICT_CAPACITY
            self.capacity_stage = "unmeasured"
            self.verdict_reasons.append(f"free flash on {FLASH_PATH} could not be measured ({self.flash_note or 'no answer'})")
            return
        if self.flash_shortfall(credit) and not self.args.skip_flash_check:
            self.verdict = VERDICT_CAPACITY
            self.capacity_stage = "preflight"
            reason = f"free flash {self.flash_avail} < estimated need {self.flash_required}"
            freed = credit + self.plan_prune_credit
            if freed:
                reason += f" (after about {freed} freed by automatic cleanup)"
            reason += f"; short by {self.flash_shortfall_bytes} bytes"
            self.verdict_reasons.append(reason)
        else:
            self.verdict = VERDICT_ALLOWED

    # -------------------------------------------------------------- report

    def render_preflight_report(self) -> None:
        # NOTE(InstallerCliUX): human-facing step/info strings in this method
        # are owned by InstallerCliUX; key=value lines are the stable contract.
        step("Preflight report")
        info(
            "Status so far uses private volatile staging under "
            "/var/volatile/codex-install-* only."
        )
        if self.args.preflight_only:
            info(
                "No persistent hub paths have been written, pruned, handed off, "
                "installed, or restarted yet."
            )
        else:
            info(
                "So far only dead legacy data (see removed_legacy lines) may "
                "have been removed; nothing has been handed off, installed, "
                "or restarted yet."
            )
        if self.args.preflight_only:
            info(
                "Mode: --preflight-only — stages, verifies, compares, and "
                "prints a terminal verdict; performs no persistent writes "
                "and no service actions."
            )
        if self.first_install:
            info(
                "Install mode: first install — the hub has no configuration "
                "of ours yet, so configuration candidates are written."
            )
        elif self.args.clean_install:
            info(
                "Install mode: explicit clean install — configuration "
                "candidates are regenerated."
            )
        else:
            info(
                "Install mode: default upgrade — existing configuration is "
                "preserved unless a candidate explicitly replaces it."
            )
        kv(f"preflight_mode={'clean' if self.args.clean_install else 'upgrade'}")
        kv(f"multi_remote={'force-off' if self.args.multi_remote_force else self.args.multi_remote or 'unchanged'}")
        if self.args.multi_remote == "on":
            info(
                f"Multiple remotes of one model: {HAL_MULTI_DEST} is the hub's own hal "
                f"(md5 {HAL_STOCK_MD5}) with per-slot remote threads and the one-remote-per-model "
                "rule lifted for remotes without a screen; rcS.local runs it from the next boot."
            )
        kv(f"two_screen={self.args.two_screen or 'unchanged'}")
        if self.args.two_screen in TWO_SCREEN_SETTINGS:
            info(
                f"Two remotes with a screen: {HAL_REMOTES_DEST} is the hub's own hal "
                f"(md5 {HAL_STOCK_MD5}) with the link to screen remotes kept per radio slot "
                f"(md5 {HAL_REMOTES_MD5}); rcS.local runs it from the next boot"
                + (", for that boot only." if self.args.two_screen.endswith("once") else ".")
            )
        if self.args.ntp_servers is None:
            kv("ntp_servers=unchanged")
        else:
            kv(f"ntp_servers={','.join(self.args.ntp_servers) or 'public'}")
        kv(f"candidate_count={len(self.candidates)}")
        kv(f"changed_count={len(self.active_candidates())}")
        info(
            "Candidate destinations and nonsensitive expected MD5 hashes "
            "(sensitive values redacted):"
        )
        for index, cand in enumerate(self.candidates):
            shown = "<hidden>" if cand.sensitive else cand.md5
            kv(
                f"candidate index={index} dest={cand.dest} bytes={cand.bytes} md5={shown} "
                f"mode={cand.mode} kind={cand.kind} action={cand.action} flash={cand.flash_bytes}"
            )
            info(
                f"candidate[{index}] path={cand.dest} expected_md5={shown} "
                f"bytes={cand.bytes} mode={cand.mode} action={cand.action}"
            )
        if not self.args.clean_install:
            kv(f"protected_upgrade_paths={','.join(UPGRADE_PROTECTED_PATHS)}")
            info(
                "Upgrade protects existing configuration at: "
                + ", ".join(UPGRADE_PROTECTED_PATHS)
            )
        kv(
            f"backup_generations handoff={self.generations['handoff']} "
            f"resource={self.generations['resource']} settings={self.generations['settings']} "
            f"update={self.generations['update']}"
        )
        kv(f"handoff_estimate_bytes={self.handoff_estimate}")
        kv(f"flash_capacity_check={'two-phase-commit' if self.flash_avail is None else 'measured'}")
        kv(f"forward_total_bytes={self.forward_total}")
        kv(f"rollback_total_bytes={self.rollback_total}")
        kv(f"staged_total_bytes={self.staged_total}")
        kv(f"ram_free_bytes={self.ram_free_bytes}")
        kv(f"ram_required_bytes={self.ram_required_bytes}")
        kv(f"cache_free_bytes={self.cache_avail if self.cache_avail is not None else 'unknown'}")
        kv(f"stage_placement={self.stage_placement}")
        kv(f"batch_count={len(self.batches)}")
        if self.placement_shortfall:
            kv(f"placement_shortfall_bytes={self.placement_shortfall}")
        kv(f"flash_required_bytes={self.flash_required}")
        kv(f"legacy_credit_bytes={self.legacy_credit()}")
        kv(f"install_mode={self.install_mode}")
        kv(f"handoff_placement={'flash' if self.handoff_on_flash else 'ram'}")
        if self.tier2_dests:
            kv(f"tier2_dests={','.join(self.tier2_dests)}")
        if self.pruned_to_one or self.plan_needs_prune:
            kv(f"low_flash_prune_to_one={1 if self.pruned_to_one else 'planned'}")
            kv(f"low_flash_prune_credit_bytes={self.plan_prune_credit}")
        if self.flash_shortfall_bytes:
            kv(f"flash_shortfall_bytes={self.flash_shortfall_bytes}")
        if self.flash_avail is not None:
            kv(f"flash_total_bytes={self.flash_total}")
            kv(f"flash_free_bytes={self.flash_avail}")
            kv(f"flash_after_bytes={self.flash_after()}")
        self.render_flash_report()
        info(
            f"RAM: free={self.ram_free_bytes} required={self.ram_required_bytes} "
            f"(rollback copies {self.rollback_total} + margin {RAM_MARGIN_BYTES})"
        )
        staged, rollback, cache = self.batch_costs(self.active_candidates())
        if self.stage_placement == "cache":
            info(
                f"{plain_text_for_key('ram_short_staging')} "
                f"({staged + rollback + HANDOFF_BUDGET_BYTES + RAM_MARGIN_BYTES} bytes needed, "
                f"{self.ram_free_bytes} usable; {kib(self.cache_avail or 0)} free of {kib(self.cache_total)})."
            )
        elif len(self.batches) > 1:
            info(
                f"{plain_text_for_key('batch_install')} "
                f"Neither RAM ({self.ram_free_bytes} usable) nor /cache flash "
                f"({kib(self.cache_avail or 0) if self.cache_avail is not None else 'unknown'} free) "
                f"can hold all {len(self.active_candidates())} changed files at once, so the install runs in "
                f"{len(self.batches)} batches. Each batch is staged, installed and verified on its own, with "
                "its own verified rollback copies; a batch that fails rolls back only that batch."
            )
        if self.cache_avail is None and self.cache_note:
            info(f"/cache could not be measured ({self.cache_note}); staging stays in RAM.")
        if self.cache_avail is None and self.cache_ota_note:
            info(f"{plain_text_for_key('cache_firmware_guard')} ({self.cache_ota_note}) Staging stays in RAM.")
        if self.cache_avail is None and self.cache_space_note:
            info(f"{plain_text_for_key('cache_space')} ({self.cache_space_note}) Staging stays in RAM.")
        for reason in self.verdict_reasons:
            kv(f"verdict_reason={reason}")
            info(f"verdict_reason: {reason}")
        self.render_verdict()

    def render_flash_report(self) -> None:
        # NOTE(InstallerCliUX): human-facing prose; the key=value lines are
        # the stable contract.
        if self.flash_avail is None:
            info(
                f"Free flash couldn't be measured ({self.flash_note}): changed files "
                f"(about {kib(self.flash_written)} on flash) are written as {NEW_SUFFIX} copies "
                "first, and the install stops with no live changes if flash fills up."
            )
        else:
            if self.install_mode == "sequential":
                info(
                    f"Flash: {kib(self.flash_avail)} free of {kib(self.flash_total)}. The changed files "
                    f"are replaced one at a time, so the install needs about {kib(self.flash_required)} "
                    "at its largest step (not every new copy at once)."
                )
                if not self.handoff_on_flash:
                    info(
                        "The handoff backup is kept in RAM during this install (no flash) and saved "
                        "to the hub afterwards only if space then allows."
                    )
                for dest in self.tier2_dests:
                    info(
                        f"{dest}: its new copy alone is larger than the flash free at its step, so its "
                        "old copy (already verified in RAM) is freed first, then the verified new copy "
                        "is renamed in. The file is absent only inside that step, never partial; a "
                        "power loss there leaves the hub running over SSH without it until this "
                        "installer is run again."
                    )
                if self.pruned_to_one:
                    info("Older backup generations were pruned to the newest one of each kind to free flash for this install (see removed_legacy lines).")
                elif self.plan_needs_prune:
                    info(
                        f"When this install runs it will prune older backup generations to the newest "
                        f"one of each kind, freeing about {kib(self.plan_prune_credit)}."
                    )
            else:
                info(
                    f"Flash: {kib(self.flash_avail)} free of {kib(self.flash_total)}. The changed files "
                    f"need about {kib(self.flash_required)} while old and new copies both exist "
                    "(an estimate with a safety margin)."
                )
            if self.flash_shortfall() and self.args.skip_flash_check:
                info("--skip-flash-check: installing anyway; the install stops and rolls back if flash fills up.")
            after = self.flash_after()
            info(f"About {kib(after)} will be free afterwards.")
            if after < self.update_flash_need():
                info(
                    f"That is less than the {kib(self.update_flash_need())} a later web UI update "
                    "needs. Free some space before updating (see the README)."
                )
        for cand in self.active_candidates():
            if cand.link_source:
                kv(f"flash_link dest={cand.dest} source={cand.link_source}")
                info(
                    f"{cand.dest}: harmony-hub-root's copy of the same Dropbear at {cand.link_source} is reused "
                    "as a hard link, so it takes no extra flash."
                )
        for item in self.legacy_items:
            kv(f"legacy_cleanup class={item['class']} bytes={item['bytes']} files={item['files']} path={item['path']}")
            if item["class"] in ("root_tool_stage", "root_tool_dropbear"):
                kv(f"root_tool_leftover bytes={item['bytes']} files={item['files']} path={item['path']}")
            info(f"Dead legacy data: {item['path']} ({item['class']}, {kib(int(item['bytes']))} in {item['files']} file(s)).")
        if self.legacy_items:
            if self.args.preflight_only:
                info("Dead legacy data is removed automatically when the install runs; preflight-only removes nothing.")
            else:
                info("Dead legacy data was removed automatically before the capacity check (see removed_legacy lines).")
        if self.moosehead_bytes is not None:
            kv(
                f"extender_package bytes={self.moosehead_bytes} files={self.moosehead_files} "
                f"path={EXTENDER_PACKAGE}"
            )
            info(
                f"Harmony Hub Extender package found at {EXTENDER_PACKAGE} "
                f"({kib(self.moosehead_bytes)} in {self.moosehead_files} file(s)). It uses a large share of "
                "the hub's flash. The installer never removes it; back it up and remove it yourself only if "
                "you no longer use a Harmony Hub Extender (see docs/INSTALL.md)."
            )

    def render_verdict(self) -> None:
        # NOTE(InstallerCliUX): human-facing verdict prose is owned by
        # InstallerCliUX; the verdict= key=value line is the stable contract.
        kv(f"verdict={self.verdict}")
        info(f"Terminal verdict: {self.verdict}")
        plain_key = VERDICT_PLAIN_KEY.get(self.verdict)
        if plain_key is not None:
            for key, _pattern, what, nxt in PLAIN_ERROR_RES:
                if key == plain_key:
                    info(f"{what} {nxt}")
                    break
        if self.verdict == VERDICT_ALLOWED:
            info("ALLOWED — validation and RAM headroom are sufficient for the selected mode.")
            if self.args.preflight_only:
                info(
                    "Preflight-only complete: volatile staging will be removed; "
                    "no persistent changes or service actions were performed."
                )
            else:
                if self.install_mode == "sequential":
                    info(
                        "Persistent install may proceed after this report: files are replaced "
                        f"one at a time ({NEW_SUFFIX} copy, verify, rename; codex_webui last), "
                        "with verified rollback copies in RAM throughout."
                    )
                else:
                    info(
                        "Persistent install may proceed after this report "
                        f"({NEW_SUFFIX} copies, then same-directory renames)."
                    )
        elif self.verdict == VERDICT_CAPACITY and self.capacity_stage == "unmeasured":
            info(
                f"BLOCKED_CAPACITY — the installer couldn't measure the hub's free flash ({self.flash_note or 'no answer'}), "
                "so it can't tell whether the update fits. Nothing was installed."
            )
            info(
                "Restart the hub and run the installer again. If it still can't measure, pass "
                "--skip-flash-check to install anyway: the install then stops and goes back to the "
                "previous software if flash fills up."
            )
        elif self.verdict == VERDICT_CAPACITY and self.capacity_stage == "preflight":
            info(
                f"BLOCKED_CAPACITY — not enough free flash: about {kib(self.flash_required)} needed, "
                f"{kib(self.flash_avail or 0)} free (short by {kib(self.flash_shortfall_bytes)}). "
                "Nothing was installed."
            )
            if self.legacy_items:
                info(
                    f"Automatic cleanup removed {kib(self.legacy_credit())} of dead legacy data "
                    "and it still does not fit."
                )
            info(f"Free at least {kib(self.flash_shortfall_bytes)} more flash, then run the installer again:")
            older = self.prune_to_one_items()
            if older:
                info(
                    " 1. Delete older Melodious backup generations over SSH, keeping the newest "
                    "generation of each kind. Over SSH that is, for example: "
                    + "; ".join(f"rm -rf {i['path']}" for i in older[:3])
                    + ("; ..." if len(older) > 3 else "")
                    + ". The installer does this itself when an install fits after pruning; "
                    "while blocked it leaves your backups alone."
                )
            else:
                info(
                    " 1. Delete older Melodious backup generations over SSH, keeping the newest "
                    "generation of each kind (under /data/codex/resource-backups and "
                    "/data/codex-backups), after downloading a backup from the web UI if you "
                    "want to keep one."
                )
            step_no = 2
            if self.moosehead_bytes is not None:
                info(
                    f" {step_no}. The Harmony Hub Extender package at {EXTENDER_PACKAGE} "
                    f"({kib(self.moosehead_bytes)}) is a likely cause of the shortfall. Back it up "
                    "and remove it yourself only if you no longer use a Harmony Hub Extender "
                    "(don't delete it if you still use an Extender); see \"If the hub's flash is "
                    "full\" in docs/INSTALL.md."
                )
                step_no += 1
            info(
                f" {step_no}. Then run the installer again. Or pass --skip-flash-check to try "
                "anyway: the install still stops and rolls back to the previous software if "
                "flash fills up."
            )
        elif self.verdict == VERDICT_CAPACITY:
            info(
                "BLOCKED_CAPACITY — flash filled up while writing the new copies; "
                "they were removed and no live file changed."
            )
        elif self.verdict == VERDICT_ROLLBACK_CAPACITY:
            info(
                f"{plain_text_for_key('rollback_capacity')} "
                "The hub cannot hold the files this update needs to stage, in RAM or on /cache flash, "
                "even one file at a time. Nothing was written."
            )
            if self.placement_reason:
                info(self.placement_reason)
            info(
                "Free memory on the hub (reboot it, or stop what else is running), "
                "and free space on /cache (old crashlog-*.json files and Melodious logs live there). "
                "Then run the installer again."
            )
        elif self.verdict == VERDICT_CONFIG_UNCERTAIN:
            info(
                "BLOCKED_CONFIGURATION_UNCERTAINTY — required configuration "
                "state is missing or ambiguous for default upgrade; pass "
                "--hub-id or use --clean-install. No persistent changes."
            )
        else:
            info(
                "BLOCKED_VALIDATION_FAILURE — staging, path, hash, or probe "
                "validation failed; see verdict_reason lines above. "
                "No persistent changes."
            )

    # -------------------------------------------------------------- mutate

    def stage_rollback_copies(self, cands: list[Candidate] | None = None) -> None:
        step("Preparing volatile rollback copies")
        # Build rollback records in candidate install order (replaces and
        # creates interleaved) so reversed() rollback is true reverse order.
        for index, cand in enumerate(cands if cands is not None else self.active_candidates()):
            if cand.action == "replace":
                state = self.probe[cand.dest]
                rb = f"{self.work_root}/rb-{index:02d}-{cand.dest.rsplit('/', 1)[-1]}"
                cmd = (
                    f"cp -p {remote_quote(cand.dest)} {remote_quote(rb)} && "
                    f"chmod 600 {remote_quote(rb)} && "
                    f"md5sum {remote_quote(rb)}"
                )
                out = self.run_remote(cmd, timeout=90, quiet=True)
                match = MD5_LINE_RE.match(out.strip().splitlines()[-1])
                if not match or match.group(1) != state.get("md5"):
                    raise RuntimeError(f"rollback copy verification failed for {cand.dest}")
                old_flash = cand.flash_bytes * int(state.get("size", "0")) // max(cand.bytes, 1)
                self.changed.append(
                    {
                        "dest": cand.dest,
                        "mode": state.get("mode", cand.mode),
                        "md5": state.get("md5", ""),
                        "rb": rb,
                        "was_absent": False,
                        "done": False,
                        # Flash a rollback of this file gives back (new copy
                        # removed) minus what it needs (original written):
                        # restores run biggest gain first (restore_order).
                        "flash_delta": (0 if cand.link_source else cand.flash_bytes) - old_flash,
                    }
                )
                shown = "<hidden>" if cand.sensitive else state.get("md5")
                info(f"rollback copy ready dest={cand.dest} mode={state.get('mode')} md5={shown}")
            elif cand.action == "create":
                self.changed.append(
                    {
                        "dest": cand.dest,
                        "mode": cand.mode,
                        "md5": "",
                        "rb": "",
                        "was_absent": True,
                        "done": False,
                        "flash_delta": 0 if cand.link_source else cand.flash_bytes,
                    }
                )

    def prune_handoffs(self, keep: int = HANDOFF_KEEP) -> None:
        """Keep only the newest `keep` installer handoff generations.

        Only installer-owned webui-handoff-<stamp> directories directly under
        HANDOFF_ROOT are ever removed; other backups are never touched.
        """
        step(f"Pruning installer handoff backups (keeping newest {keep})")
        old = sorted(self.handoff_dirs)[: max(0, len(self.handoff_dirs) - keep)]
        for path in old:
            if not re.match(rf"^{re.escape(HANDOFF_ROOT)}/webui-handoff-\d{{8}}-\d{{6}}$", path):
                raise RuntimeError(f"refusing to prune unexpected path {path!r}")
            code, _out, err = self.run_remote_rc(f"rm -rf {remote_quote(path)}", timeout=60)
            if code != 0:
                info(f"warning: could not prune {path}: {err.strip()}")
            else:
                kv(f"pruned={path}")
        if not old:
            info("nothing to prune")

    def create_handoff(self, root: str | None = None) -> str:
        """Create the bounded handoff backup under `root` (default flash).

        With a root under the RAM staging tree this is the low-flash
        variant (#411): same contents, format, and budget, no flash used;
        persist_ram_handoff() saves it to flash after a successful install
        when space allows. Returns the created directory path.
        """
        root = root or HANDOFF_ROOT
        step("Creating bounded handoff backup" + ("" if root == HANDOFF_ROOT else " (RAM, low-flash install)"))
        sized: list[tuple[str, int]] = []
        for path in HANDOFF_REQUIRED_PATHS:
            state = self.probe.get(path, {})
            if state.get("kind") == "regular":
                sized.append((path, int(state.get("size", "0"))))
        cmd = (
            "S=$(date -u +%Y%m%d-%H%M%S); "
            f"B={root}; "
            'I="$B/.incomplete-webui-handoff-$S"; '
            'mkdir -p "$B" || exit 1; '
            'mkdir "$I" || exit 1; '
            "tot=0; "
        )
        for path, size in sized:
            cmd += (
                f"sz={size}; "
                f"if [ $((tot + sz)) -le {HANDOFF_BUDGET_BYTES} ]; then "
                f"n=$(echo {remote_quote(path)} | sed 's#/#_#g'); "
                f'cp -p {remote_quote(path)} "$I/$n" || {{ rm -rf "$I"; exit 1; }}; '
                "tot=$((tot + sz)); "
                f'else echo "handoff_skipped={path}"; fi; '
            )
        cmd += (
            'mv "$I" "$B/webui-handoff-$S" || { rm -rf "$I"; exit 1; }; '
            'echo "handoff=$B/webui-handoff-$S"'
        )
        out = self.run_remote(cmd, timeout=120)
        for line in out.strip().splitlines():
            info(line)
        created = [line[len("handoff="):] for line in out.strip().splitlines() if line.startswith("handoff=")]
        if not created:
            raise RuntimeError("handoff directory rename did not complete")
        if root == HANDOFF_ROOT:
            self.handoff_dirs.append(created[-1])
            self.run_handoff_dir = created[-1]
        return created[-1]

    def create_handoff_ram(self) -> None:
        """Handoff backup in the RAM staging tree (low-flash installs).

        It stays in self.stage for the whole run, so a batched install can
        still save it to flash after the last batch."""
        self.handoff_ram_dir = self.create_handoff(f"{self.stage}/handoff-backups")
        kv(f"handoff_ram={self.handoff_ram_dir}")

    def persist_ram_handoff(self) -> None:
        """Save the RAM handoff backup to flash after a verified install.

        Best effort: the install has already succeeded and been verified,
        so failing to keep the backup (flash filled again) only loses the
        extra manual-recovery copy; it never fails the install.
        """
        if not self.handoff_ram_dir:
            return
        try:
            self.measure_flash()
            est = self.handoff_estimate // 2 + 1024 if self.active_candidates() else 0
            if est and self.flash_avail is not None and self.flash_avail < est + flash_margin(est):
                kv("handoff_persisted=0")
                info(
                    f"The handoff backup stayed in RAM only: about {kib(est + flash_margin(est))} "
                    f"of flash would be needed to keep it on the hub and {kib(self.flash_avail)} is "
                    "free. The verified RAM rollback copies protected the install itself; they are "
                    "gone now, as staging always is."
                )
                return
            cmd = (
                "S=$(date -u +%Y%m%d-%H%M%S); "
                f"B={HANDOFF_ROOT}; "
                'I="$B/.incomplete-webui-handoff-$S"; '
                'mkdir -p "$B" || exit 1; '
                'mkdir "$I" || exit 1; '
                f'cp -r {remote_quote(self.handoff_ram_dir)}/* "$I"/ || {{ rm -rf "$I"; exit 1; }}; '
                'mv "$I" "$B/webui-handoff-$S" || { rm -rf "$I"; exit 1; }; '
                'echo "handoff=$B/webui-handoff-$S"'
            )
            out = self.run_remote(cmd, timeout=120)
            created = [line[len("handoff="):] for line in out.strip().splitlines() if line.startswith("handoff=")]
            if not created:
                raise RuntimeError("handoff directory rename did not complete")
            self.handoff_dirs.append(created[-1])
            kv(f"handoff_persisted={created[-1]}")
            info(f"RAM handoff backup saved to the hub at {created[-1]}")
            keep = LOW_FLASH_KEEP if self.pruned_to_one else HANDOFF_KEEP
            self.prune_handoffs(keep)
        except Exception as exc:
            kv("handoff_persisted=0")
            info(
                f"warning: the RAM handoff backup could not be kept on the hub ({exc}); "
                "the install itself already succeeded and was verified."
            )

    def remove_root_tool_leftovers(self) -> None:
        """Compatibility alias: cleanup is automatic (clean_legacy_data)."""
        self.clean_legacy_data()

    def report_flash_after_install(self) -> None:
        self.measure_flash()
        if self.flash_avail is None:
            return
        kv(f"flash_free_after_bytes={self.flash_avail}")
        info(f"Flash free after the install: {kib(self.flash_avail)}.")
        if self.flash_avail < self.update_flash_need():
            info(
                f"A later web UI update needs about {kib(self.update_flash_need())}. "
                "Free some space before updating (see the README)."
            )

    def remove_new_copies(self) -> list[str]:
        """Remove every <dest>.codex-new this run wrote; return those that failed."""
        failed = []
        for path in self.new_copies:
            code, _out, _err = self.run_remote_rc(clear_temp_command(path), timeout=30)
            if code != 0:
                failed.append(path)
        self.new_copies = []
        return failed

    def write_temp(self, new: str, command: str, timeout: int) -> tuple[int, str, str]:
        """Run `command`, which writes <dest>.codex-new, once that name is clear."""
        code, out, err = self.run_remote_rc(f"{clear_temp_command(new)} && {command}", timeout=timeout)
        if code == TEMP_NAME_TAKEN:
            self.new_copies.remove(new)  # not this run's, so the rollback leaves it alone too
            raise InstallFailure(f"could not write {new}: {err.strip()}")
        return code, out, err

    def link_new_copy(self, cand: Candidate, new: str) -> bool:
        """Hard-link an identical (or equivalent) file already on the hub as <dest>.codex-new."""
        code, out, err = self.write_temp(
            new,
            f"ln {remote_quote(cand.link_source)} {remote_quote(new)} && "
            f"chmod {remote_quote(cand.mode)} {remote_quote(new)} && "
            f"md5sum {remote_quote(new)}",
            timeout=60,
        )
        lines = out.strip().splitlines()
        match = MD5_LINE_RE.match(lines[-1]) if code == 0 and lines else None
        if match and match.group(1) == cand.link_md5:
            info(f"linked dest={new} to {cand.link_source} (no extra flash)")
            cand.linked = True
            return True
        self.run_remote_rc(f"rm -f {remote_quote(new)}", timeout=30)
        info(f"could not link {cand.link_source} ({err.strip() or 'verification failed'}); copying instead")
        # The bytes were not staged (the link was expected), so fetch them now
        # and stage this one file before the copy below runs.
        cand.link_source = ""
        cand.link_md5 = ""
        cand.link_bytes = 0
        self.upload_candidates([cand])
        self.verify_stage_md5([cand])
        return False

    def write_new_copies(self) -> None:
        """Phase 1: write and verify <dest>.codex-new next to every changed dest."""
        step(f"Phase 1: writing verified {NEW_SUFFIX} copies (no live file changes)")
        for cand in self.active_candidates():
            new = cand.dest + NEW_SUFFIX
            self.new_copies.append(new)
            if cand.link_source and self.link_new_copy(cand, new):
                continue
            cmd = (
                f"cp {remote_quote(f'{self.work_root}/{cand.staged_name}')} {remote_quote(new)} && "
                f"chmod {remote_quote(cand.mode)} {remote_quote(new)} && "
                f"md5sum {remote_quote(new)}"
            )
            code, out, err = self.write_temp(new, cmd, timeout=180)
            lines = out.strip().splitlines()
            match = MD5_LINE_RE.match(lines[-1]) if code == 0 and lines else None
            if not match or match.group(1) != cand.md5:
                left = self.remove_new_copies()
                reason = err.strip() or "copy verification failed"
                if left:
                    raise InstallFailure(
                        f"could not write {new} ({reason}) and could not remove {left}"
                    )
                raise CapacityAbort(f"could not write {new}: {reason}")
            info(f"staged dest={new} bytes={cand.bytes}")

    def install_sequence(self) -> None:
        """Phase 2: rename each verified copy over its destination, codex_webui last."""
        step("Phase 2: renaming new copies into place (codex_webui last)")
        for cand in self.active_candidates():
            new = cand.dest + NEW_SUFFIX
            code, _out, err = self.run_remote_rc(
                f"mv -f {remote_quote(new)} {remote_quote(cand.dest)}", timeout=60
            )
            if code != 0:
                raise InstallFailure(f"rename failed for {cand.dest}: {err.strip()}")
            self.new_copies.remove(new)
            for item in self.changed:
                if item["dest"] == cand.dest:
                    item["done"] = True
            info(f"installed dest={cand.dest} mode={cand.mode} bytes={cand.link_bytes if cand.linked else cand.bytes}")

    def measure_step_flash(self, need: int) -> int | None:
        """Free flash right now, for one sequential step that wants `need`.

        A reading under `need` is taken again (FLASH_SETTLE_READS times at
        most, while it keeps rising): space freed by the previous step is
        reported only once its erase blocks have been erased. None when the
        probe gives no answer; the step then follows the preflight plan.
        """
        self.measure_flash()
        avail = self.flash_avail
        reads = 0
        while avail is not None and avail < need and reads < FLASH_SETTLE_READS:
            time.sleep(FLASH_SETTLE_SECONDS)
            self.measure_flash()
            reads += 1
            if self.flash_avail is None or self.flash_avail <= avail:
                break
            avail = self.flash_avail
        return avail

    def write_new_copy(self, cand: Candidate, new: str) -> str:
        """Write and verify <dest>.codex-new; return "" or the failure reason."""
        if cand.link_source and self.link_new_copy(cand, new):
            return ""
        cmd = (
            f"cp {remote_quote(f'{self.work_root}/{cand.staged_name}')} {remote_quote(new)} && "
            f"chmod {remote_quote(cand.mode)} {remote_quote(new)} && "
            f"md5sum {remote_quote(new)}"
        )
        code, out, err = self.write_temp(new, cmd, timeout=180)
        lines = out.strip().splitlines()
        match = MD5_LINE_RE.match(lines[-1]) if code == 0 and lines else None
        if not match or match.group(1) != cand.md5:
            return err.strip() or "copy verification failed"
        info(f"staged dest={new} bytes={cand.bytes}")
        return ""

    def prune_for_step(self, dest: str) -> bool:
        """A write ran out of flash: prune backups to the newest generation
        of each kind, once per run. True when there was something to prune."""
        if self.pruned_to_one or not self.prune_to_one_items():
            return False
        kv(f"low_flash_prune_for={dest}")
        self.prune_backups_to_one()
        return True

    def free_old_copy(self, cand: Candidate) -> None:
        """Tier 2: stop any running copy and free the old file, whose
        verified rollback copy is in RAM.

        The file is emptied before it is removed. Emptying gives the flash
        back even while something still has the file open, which removing
        alone does not (on Hub 1 a removed codex_webui kept its 892 KB
        until the update ended, and the new copy ran out of flash). While
        the old copy is still executing the hub refuses to empty it
        ("Text file busy"), so this waits for it to go, at most 15 s,
        killing it outright after 5. If it never goes, the file is
        untouched. Once emptied it is marked done, so any failure from
        there restores it.
        """
        base = cand.dest.rsplit("/", 1)[-1]
        self.tier2_used.append(cand.dest)
        code, out, err = self.run_remote_rc(free_old_copy_command(cand.dest), timeout=60)
        if code != 0 or "emptied" not in out:
            raise InstallFailure(
                f"could not free {cand.dest} for its replacement: {base} is still running ({err.strip() or 'no answer'})"
            )
        for item in self.changed:
            if item["dest"] == cand.dest:
                item["done"] = True
        code, _out, err = self.run_remote_rc(f"rm -f {remote_quote(cand.dest)}", timeout=30)
        if code != 0:
            raise InstallFailure(f"could not free {cand.dest} for its replacement: {err.strip()}")
        kv(f"tier2_freed={cand.dest}")
        info(
            f"freed {cand.dest} before writing its replacement "
            "(previous copy verified in RAM)"
        )

    def install_files_sequentially(self) -> None:
        """Low-flash install (#411, #452): replace one file at a time, codex_webui last.

        Per file: measure free flash again, then write and verify
        <dest>.codex-new beside the destination and rename it over (tier
        1). The peak flash is the largest single step, not every new copy
        at once. When the measured free flash does not cover the new copy
        plus the margin, or the write runs out of flash anyway, a file
        being replaced goes tier 2 instead of failing the install: any
        running copy is stopped and the old file freed first (its verified
        rollback copy is in RAM, and the destination is marked done
        immediately so any failure from here restores it), then the new
        copy is written and renamed in. A write that still runs out of
        flash prunes backups to the newest generation and tries once more.
        Only then does the step raise InstallFailure: the caller rolls
        back every file touched so far from RAM, leaving the hub on its
        previous software.
        """
        step("Installing files one at a time (low-flash sequential install)")
        for cand in self.active_candidates():
            new = cand.dest + NEW_SUFFIX
            self.new_copies.append(new)
            replace = cand.action == "replace"
            new_cost = 0 if cand.link_source else cand.flash_bytes
            need1 = new_cost + flash_margin(new_cost) if new_cost else 0
            avail = self.measure_step_flash(need1)
            # A running binary the plan frees first (held_binary) goes tier 2
            # whatever the measurement says, as forecast: its old copy's
            # flash comes back only once its program stops.
            planned_stop = replace and cand.dest in self.tier2_dests and cand.dest in self.held_open_paths and held_binary(cand.dest)
            if avail is None:
                tier2 = cand.dest in self.tier2_dests
            else:
                tier2 = replace and (avail < need1 or planned_stop)
                kv(f"step_flash dest={cand.dest} free={avail} need={need1} tier={2 if tier2 else 1}")
            reason = ""
            if not tier2:
                reason = self.write_new_copy(cand, new)
                if reason and NO_SPACE_TEXT in reason:
                    # Out of flash with the old copy still in place. Nothing
                    # live has changed in this step: drop the partial copy
                    # and go on to tier 2 (a new file has no old copy to
                    # free, so it gets the backup prune and one more try).
                    self.run_remote_rc(f"rm -f {remote_quote(new)}", timeout=30)
                    kv(f"step_no_space dest={cand.dest} tier=1")
                    info(f"{cand.dest}: not enough flash to write the new copy beside the old one ({reason})")
                    if replace:
                        tier2 = True
                    elif self.prune_for_step(cand.dest):
                        reason = self.write_new_copy(cand, new)
                elif reason:
                    raise InstallFailure(f"could not write {new}: {reason}")
            if tier2:
                self.free_old_copy(cand)
                reason = self.write_new_copy(cand, new)
                if reason and NO_SPACE_TEXT in reason:
                    self.run_remote_rc(f"rm -f {remote_quote(new)}", timeout=30)
                    kv(f"step_no_space dest={cand.dest} tier=2")
                    if self.prune_for_step(cand.dest):
                        reason = self.write_new_copy(cand, new)
            if reason:
                raise InstallFailure(f"could not write {new}: {reason}")
            code, _out, err = self.run_remote_rc(
                f"mv -f {remote_quote(new)} {remote_quote(cand.dest)}", timeout=60
            )
            if code != 0:
                raise InstallFailure(f"rename failed for {cand.dest}: {err.strip()}")
            self.new_copies.remove(new)
            for item in self.changed:
                if item["dest"] == cand.dest:
                    item["done"] = True
            info(f"installed dest={cand.dest} mode={cand.mode} bytes={cand.link_bytes if cand.linked else cand.bytes}")

    def install_batch(self, index: int, batch: list[Candidate], placement: str) -> None:
        """Stage, install and verify one batch (#453).

        Everything a batch needs (its candidates and its rollback copies) is
        staged first, in RAM or on /cache flash, and freed again once the
        batch is verified, so a hub that cannot hold the whole update at once
        still gets through it. A batch that fails rolls back only itself; the
        batches before it are already installed and verified. The last batch
        keeps its rollback copies until the install has finished wiring and
        the smoke test, exactly as a single-batch install always has.
        """
        self.batch_index = index
        self.current_batch = batch
        self.changed = []
        self.new_copies = []
        if placement == "cache":
            self.create_cache_stage()
        else:
            self.work_root = self.stage
            self.stage_placement = "ram"
        if len(self.batches) > 1:
            step(f"Batch {index + 1} of {len(self.batches)} ({len(batch)} file(s), staged on {placement})")
        self.upload_candidates(batch)
        self.verify_stage_md5(batch)
        if index == 0:
            # The handoff backup is taken once, after the first batch has been
            # verified on the hub and before anything is installed.
            if self.install_mode == "sequential" and not self.handoff_on_flash:
                self.create_handoff_ram()
            else:
                self.create_handoff()
                self.prune_handoffs()
        self.stage_rollback_copies(batch)
        if self.install_mode == "sequential":
            self.install_files_sequentially()
        else:
            self.write_new_copies()
            self.install_sequence()
        self.verify_installed()
        if index < len(self.batches) - 1:
            self.release_batch()
        else:
            self.current_batch = None

    def release_batch(self) -> None:
        """Free a verified batch's staged files and rollback copies."""
        batch = self.current_batch or []
        if self.work_root and self.work_root != self.stage:
            code, out, _err = self.run_remote_rc(f"rm -rf {remote_quote(self.work_root)}", timeout=60)
            if code != 0:
                info(f"warning: could not remove the /cache staging tree {self.work_root}: {out.strip()}")
            else:
                kv(f"staging_removed={self.work_root}")
            self.work_root = self.stage
        else:
            paths = [f"{self.work_root}/{cand.staged_name}" for cand in batch]
            paths += [str(item["rb"]) for item in self.changed if item["rb"]]
            if paths:
                self.run_remote_rc(
                    "rm -f " + " ".join(remote_quote(p) for p in paths), timeout=60
                )
        self.current_batch = None

    def restart_after_rollback(self) -> None:
        """Restart services after a rollback freed a running file (tier 2).

        A tier-2 step stops the running copy (e.g. codex_webui) so its old
        flash is really reclaimable. If the install then fails and rolls
        back, the old file is restored but nothing starts it again (init.sh
        starts services at boot only), so do it here, best effort.
        """
        if not self.tier2_used:
            return
        try:
            self.start_services()
        except Exception as exc:
            info(f"warning: could not restart services after rollback ({exc}); reboot the hub or run the installer again")

    def verify_installed(self) -> None:
        step("Verifying installed bytes, hashes, and modes")
        active = self.active_candidates()
        states = self.file_status([c.dest for c in active])
        for cand in active:
            state = states[cand.dest]
            # A linked Dropbear is the root tool's copy, which may be the other build.
            want_bytes, want_md5 = (cand.link_bytes, cand.link_md5) if cand.linked else (cand.bytes, cand.md5)
            if state["kind"] != "regular":
                raise InstallFailure(f"post-install verification failed for {cand.dest}: kind={state['kind']}")
            if int(state["size"], 10) != want_bytes:
                raise InstallFailure(
                    f"post-install byte mismatch for {cand.dest}: "
                    f"expected {want_bytes} got {state['size']}"
                )
            if state["md5"] != want_md5:
                raise InstallFailure(f"post-install checksum mismatch for {cand.dest}")
            if state["mode"] != cand.mode:
                raise InstallFailure(
                    f"post-install mode mismatch for {cand.dest}: "
                    f"expected {cand.mode} got {state['mode']}"
                )
        info("installed candidates verified")

    def restore_item(self, item: dict[str, object]) -> str:
        """Put one file back from its verified rollback copy; "" or the reason.

        A rollback runs when flash has just run out, so it must not need
        free flash. First try the safe way, the original beside the new copy
        and a rename (atomic). When that has no room, remove the new copy
        first: that gives back about what the original takes, so the write
        needs no free space of its own. Only done once the rollback copy is
        checked against the original's MD5, so the only copy is never
        removed unchecked. The file is absent for a moment, never partial;
        the verified copy stays in RAM until the restore has succeeded.
        Reads of free flash lag a few seconds behind erases, so a refusal
        is tried again after a pause.
        """
        dest, rb, mode, md5 = (str(item[key]) for key in ("dest", "rb", "mode", "md5"))
        tmp = dest + RESTORE_SUFFIX
        q = remote_quote
        clear = clear_temp_command(tmp)
        write = f"cp {q(rb)} {q(tmp)} && chmod {q(mode)} {q(tmp)} && mv -f {q(tmp)} {q(dest)}"
        code, out, err = self.run_remote_rc(f"{clear} && {write}", timeout=180)
        if code == 0:
            return ""
        reason = (err or out).strip() or "restore failed"
        self.run_remote_rc(clear, timeout=30)
        if NO_SPACE_TEXT not in reason:
            return reason
        info(f"{dest}: no room to write the original beside the new copy; removing the new copy first")
        free_first = (
            f"{clear} && set -- $(md5sum {q(rb)}); [ \"$1\" = {q(md5)} ] && rm -f {q(tmp)} {q(dest)} && {write}"
        )
        for attempt in range(RESTORE_ATTEMPTS):
            code, out, err = self.run_remote_rc(free_first, timeout=180)
            if code == 0:
                return ""
            reason = (err or out).strip() or "the rollback copy did not match its recorded MD5"
            self.run_remote_rc(clear, timeout=30)
            if NO_SPACE_TEXT not in reason or attempt == RESTORE_ATTEMPTS - 1:
                break
            time.sleep(FLASH_SETTLE_SECONDS)
        return reason

    def rollback_changes(self, trigger: str) -> None:
        step("Rolling back changed paths")
        info(f"trigger: {trigger}")
        if len(self.batches) > 1:
            info(
                f"Only batch {self.batch_index + 1} of {len(self.batches)} is rolled back; the batches "
                "before it were installed and verified and stay as they are."
            )
        incomplete = False
        for path in self.remove_new_copies():
            incomplete = True
            info(f"ROLLBACK FAILED could not remove leftover {path}")
        done_items = [item for item in self.changed if item["done"]]
        for item in restore_order(done_items):
            dest = str(item["dest"])
            if item["was_absent"]:
                code, out, _err = self.run_remote_rc(f"rm -f {remote_quote(dest)}", timeout=30)
                if code != 0:
                    incomplete = True
                    info(f"ROLLBACK FAILED remove new path {dest}: {out.strip()}")
                    continue
                info(f"removed new path {dest} (original absence recorded)")
                continue
            reason = self.restore_item(item)
            if reason:
                incomplete = True
                info(f"ROLLBACK FAILED restore {dest}: {reason}")
                continue
            info(f"restored {dest} mode={item['mode']}")
        # verify rollback
        for item in done_items:
            dest = str(item["dest"])
            if item["was_absent"]:
                code, _out, _err = self.run_remote_rc(f"test ! -e {remote_quote(dest)}", timeout=30)
                if code != 0:
                    incomplete = True
                    info(f"ROLLBACK VERIFY FAILED path still present: {dest}")
                continue
            if self.remote_md5(dest) != item["md5"]:
                incomplete = True
                info(f"ROLLBACK VERIFY FAILED md5 for {dest}")
        if incomplete:
            self.preserve_stage = True
            raise RuntimeError(
                f"rollback incomplete; staged tree preserved for manual recovery at {self.stage}. "
                "Do NOT reboot (it is in RAM); inspect the staged rollback copies and restore manually."
            )
        info("rollback verified: all changed paths restored")
        self.cleanup_stage()

    def cleanup_stage(self) -> None:
        if not self.stage or self.preserve_stage:
            return
        step("Cleaning owned staging tree")
        for path in dict.fromkeys([self.stage, self.work_root]):
            if not path:
                continue
            code, out, _err = self.run_remote_rc(
                f"rm -rf {remote_quote(path)}", timeout=60
            )
            if code != 0:
                info(f"warning: could not remove staging tree {path}: {out.strip()}")
            else:
                kv(f"staging_removed={path}")
        self.stage = ""
        self.work_root = ""

    # -------------------------------------------------------------- finish

    def post_install_wiring(self) -> None:
        step("Post-install wiring")
        bin_names = bin_manifest_names()
        bin_chmod = " ".join(f"/data/codex/bin/{n}" for n in bin_names)
        # The Dropbear links and the repair flag (read, then deleted, by
        # codexactivity.lua) are finished by renaming a temp name into
        # place, never `ln -sf` (unlinks the working link first) or a bare
        # `: >` on a special builtin: on a full flash either could destroy
        # the links SSH needs after reboot. A link already pointing at
        # dropbearmulti and a flag already present are left alone. The
        # stock BusyBox has no sync applet, so there is no sync to call.
        # Same wiring as desktop hub_update.sh's apply_wiring.
        post = (
            "mkdir -p /data/codex/bin /data/codex/modules/usb-net /etc/dropbear /home/root/.ssh /data/codexmqtt /pkg/codexactivity /pkg/codexmqtt /pkg/haautomation; "
            "ok=1; "
            "for d in dropbear dropbearkey; do "
            "t=$(ls -l /data/codex/bin/$d 2>/dev/null | sed 's/.* -> //'); "
            "if [ \"$t\" != \"dropbearmulti\" ]; then "
            "rm -f /data/codex/bin/$d.codex-new-link; "
            "ln -s dropbearmulti /data/codex/bin/$d.codex-new-link 2>/dev/null && mv -f /data/codex/bin/$d.codex-new-link /data/codex/bin/$d 2>/dev/null || { ok=0; rm -f /data/codex/bin/$d.codex-new-link; }; "
            "fi; done; "
            f"chmod 755 {bin_chmod} /data/codex/init.sh /data/codex/offline_egress_guard.sh "
            "/data/codex/recovery_ap.sh /data/codex/codex_breadcrumb.sh /data/codex/ble_service.sh /data/codex/hubd_service.sh /data/codex/bundled_plugins.sh /data/codex/usb_eth_service.sh /data/codex/usb_port_service.sh /usr/sbin/dropbear "
            "/usr/sbin/dropbearkey /etc/init.d/rcS.local; "
            "chmod 644 /data/codex/modules/usb-net/r8152.ko /data/codex/modules/usb-net/usbnet.ko /data/codex/modules/usb-net/asix.ko /data/codex/modules/usb-net/cdc_ether.ko /data/codex/modules/usb-net/cdc_ncm.ko /data/codex/modules/usb-net/ax88179_178a.ko /data/codex/modules/usb-net/README.md 2>/dev/null || true; "
            "chmod 600 /data/codexmqtt/config.json 2>/dev/null || true; "
            f"[ -f {REPAIR_REMOTE_MAPS_FLAG} ] || {{ cp /dev/null {REPAIR_REMOTE_MAPS_FLAG}.codex-new 2>/dev/null && mv -f {REPAIR_REMOTE_MAPS_FLAG}.codex-new {REPAIR_REMOTE_MAPS_FLAG} 2>/dev/null || ok=0; }}; "
            "[ \"$ok\" = 1 ] && echo wiring_ok || echo wiring_failed"
        )
        out = self.run_remote(post, timeout=60, quiet=True)
        if "wiring_ok" not in out:
            raise RuntimeError(
                "post-install wiring failed on the hub (the Dropbear SSH links or the "
                "repair_remote_maps flag), so SSH might not start after the reboot. "
                "Free space on the hub, then run the installer again."
            )

    def probe_hal_bound(self) -> bool:
        out = self.run_remote(hal_bound_command(), timeout=30, quiet=True).strip()
        if out not in ("bound", "stock"):
            raise RuntimeError(f"couldn't tell whether the multi-remote hal runs: {out!r}")
        return out == "bound"

    def two_screen_wanted(self) -> str | None:
        """"on" for any of the settings that run the two-screen hal."""
        return "on" if self.args.two_screen in TWO_SCREEN_SETTINGS else self.args.two_screen

    def probe_running_hal(self) -> tuple[str, dict[str, str]]:
        out = self.run_remote(running_hal_command(), timeout=60, quiet=True)
        lines = out.splitlines()
        digest = lines[0].split()[0] if lines and lines[0].split() else ""
        facts = dict(line.split("=", 1) for line in lines if "=" in line and " " not in line.split("=", 1)[0])
        if len(digest) != 32 or "gates" not in facts:
            raise RuntimeError(f"couldn't tell which hal runs: {out!r}")
        return digest, facts

    def usb_eth_on(self) -> bool:
        """USB Ethernet is switched on, read as rcS.local reads it."""
        code, out, _ = self.run_remote_raw(f"cat {USB_ETH_CONF}", timeout=30)
        return code == 0 and b"ENABLED=1" in out.splitlines()

    def usb_eth_hal_staged(self) -> bool:
        """The copy is being written for USB Ethernet, not for --two-screen on."""
        return self.two_screen_wanted() != "on" and any(c.dest == HAL_REMOTES_DEST for c in self.active_candidates())

    def drop_usb_eth_hal_without_room(self) -> None:
        """Leave the USB Ethernet copy out rather than block the whole update."""
        if not self.usb_eth_hal_staged() or self.flash_avail is None or self.flash_avail >= HAL_REMOTES_FLASH_NEED:
            return
        self.candidates = [c for c in self.candidates if c.dest != HAL_REMOTES_DEST]
        info(
            f"USB Ethernet: remote sync with Wi-Fi off was not set up. It needs {kib(HAL_REMOTES_FLASH_NEED)} "
            f"of free flash and the hub has {kib(self.flash_avail)}."
        )

    def check_two_screen(self) -> None:
        """--two-screen, or --multi-remote on a hub that runs the two-screen
        hal: record which hal runs (self.running_hal decides the reboot as much
        as the files do), and refuse the two cases that would leave
        multi-remote switched on with no hal copy to carry it."""
        if not (self.args.two_screen or self.args.multi_remote):
            return
        self.running_hal, self.running_hal_facts = self.probe_running_hal()
        active = self.running_hal_facts.get("gates", "")[:1] == "1"
        if self.args.two_screen:
            kv(f"two_screen_active={'yes' if active else 'no'}")
            kv(f"two_screen_gates={self.running_hal_facts.get('gates') or 'none'}")
        multi_after = (
            self.args.multi_remote == "on"
            if self.args.multi_remote
            else self.running_hal_facts.get("multi") == "1"
        )
        no_multi_copy = self.running_hal_facts.get("multi_copy") != "yes"
        if active and self.args.multi_remote == "on" and no_multi_copy and self.args.two_screen == "off":
            raise RuntimeError(
                "--multi-remote on with --two-screen off refused: the multi-remote copy can only be built "
                "from the stock hal, and the two-screen hal is running. Turn two-screen off first, then run "
                "--multi-remote on."
            )
        if self.args.two_screen == "off" and multi_after and no_multi_copy:
            raise RuntimeError(
                "--two-screen off refused: multi-remote is on and only the two-screen hal carries it "
                f"({HAL_MULTI_DEST} is missing), so the hub would restart into the stock hal with two "
                "remotes of one model allowed to be paired. Turn multi-remote off as well "
                "(--multi-remote off --two-screen off), then turn it back on by itself."
            )
        if self.args.two_screen == "off":
            info(
                "Remotes with a screen that are paired stay paired. The stock hal serves one of them at a "
                "time, so unpair all but one in Settings -> Remotes."
            )

    def check_multi_remote_off(self) -> None:
        """--multi-remote off while the multi-remote hal runs: refuse unless the
        slot table holds no two remotes of one model (see MULTI_REMOTE_PENDING).
        Also records whether the copy runs now (self.hal_bound), which decides
        the reboot as much as the files do: a setting saved without one (or a
        copy rcS.local didn't bind) leaves the files right and the hal wrong."""
        if self.args.multi_remote == "on":
            self.hal_bound = self.probe_hal_bound()
            kv(f"multi_remote_active={'yes' if self.hal_bound else 'no'}")
        if self.args.multi_remote != "off":
            return
        if self.args.multi_remote_force:
            # force-off: for a radio that stopped answering, check nothing that
            # needs hal. The guard is best effort; the reboot follows at once.
            self.hal_bound = self.probe_hal_bound()
            kv(f"multi_remote_active={'yes' if self.hal_bound else 'no'}")
            if self.hal_bound and self.args.no_apply_cloud_restart:
                raise RuntimeError(
                    "--multi-remote force-off refused: the multi-remote hal is running, and "
                    "--no-apply-cloud-restart would keep it running; leave out --no-apply-cloud-restart"
                )
            if self.hal_bound and not self.args.preflight_only:
                self.run_remote(f"touch {MULTI_REMOTE_PENDING} 2>/dev/null; true", timeout=30, quiet=True)
            kv("multi_remote_off_check=forced")
            info(
                "WARNING: force-off skips the radio check: if two remotes of one model are still paired, the stock hal "
                "hangs on them too. Turn it back on (--multi-remote on), unpair the extra remote, then turn it off."
            )
            return
        # Without the reboot the multi-remote hal keeps running on setting 0, and
        # once the guard lapses a pair could add a duplicate that the stock hal
        # hangs on at the next boot: refuse that before writing anything.
        no_restart = self.args.no_apply_cloud_restart
        guard = not self.args.preflight_only and not no_restart
        out = self.run_remote(multi_remote_off_check_command(guard), timeout=60, quiet=True).strip()
        self.hal_bound = out != "inactive"
        if out == "inactive":
            kv("multi_remote_off_check=inactive")
            return
        problem = ""
        if no_restart:
            problem = (
                "the multi-remote hal is running, and --no-apply-cloud-restart would keep it running after the "
                "setting is saved, with nothing to stop a second remote of one model being paired before the "
                "stock hal starts; leave out --no-apply-cloud-restart so the hub restarts"
            )
        elif out == "guard-failed":
            problem = f"the hub couldn't write {MULTI_REMOTE_PENDING}, which blocks new pairings until it restarts"
        elif out == "pairing":
            problem = "a pairing window is open on the hub; try again when it closes"
        else:
            dups = rf_duplicate_models(out)
            if dups is None:
                problem = "the hub's radio didn't list its paired remotes"
            elif dups:
                problem = (
                    f"more than one remote of the same model is paired (EquadID {dups}); the stock hal "
                    "can't run two of one model, so unpair the extra ones first (Settings → Remotes)"
                )
        if problem:
            if guard:
                self.run_remote(f"rm -f {MULTI_REMOTE_PENDING}", timeout=30, quiet=True)
            raise RuntimeError(f"--multi-remote off refused: {problem}")
        kv("multi_remote_off_check=ok")

    def hold_webui_supervision(self) -> None:
        """Tell the recovery monitor's webui supervision to stand aside.

        Best effort: a hub without the hold (an older monitor) simply has
        no supervision to fight, and the hold's expiry covers a run that
        never reaches the clear in start_services.
        """
        try:
            self.run_remote_rc(WEBUI_HOLD_SET.rstrip("; "), timeout=30)
        except Exception:
            pass

    def clear_webui_supervision_hold(self) -> None:
        """Let webui supervision resume (start_services already cleared it
        when it restarted the server; this covers the paths that did not
        get there, so a live web server is supervised again at once)."""
        try:
            self.run_remote_rc(WEBUI_HOLD_CLEAR.rstrip("; "), timeout=30)
        except Exception:
            pass

    def start_services(self) -> None:
        # Hoisted out of the f-strings below: Python before 3.12 forbids a
        # backslash (and the f-string's own quote) inside an f-string
        # expression, and this installer runs on the user's Python 3.10+.
        discover_activity = remote_quote('{"gatewayType":"codexactivity"}')
        discover_mqtt = remote_quote('{"gatewayType":"codexmqtt"}')
        start = (
            WEBUI_HOLD_SET
            + "killall codex_webui 2>/dev/null || true; killall codex_bthid_keyboard 2>/dev/null || true; "
            # A running egress guard keeps its old code until the hub restarts:
            # stop it, and the line below (or init.sh's respawn loop) starts the
            # new one, which has the Wi-Fi watchdog USB Ethernet's Wi-Fi off needs.
            + GUARD_REPLACE
            + "if ! ps | grep '[o]ffline_egress_guard.sh monitor' >/dev/null 2>&1; then "
            "/data/codex/offline_egress_guard.sh monitor >> /var/volatile/codex-init.log 2>&1 & fi; "
            # USB Ethernet, if switched on: the new worker takes over without
            # touching the wired path (see usb_eth_service.sh restart).
            + USB_ETH_RESTART
            + "if ! ps | grep '[d]ropbear' >/dev/null 2>&1; then /usr/sbin/dropbear -R -p 22; fi; "
            "mkdir -p /cache/bin; rm -f /cache/bin/bthid_keyboard.codex-new-link; "
            "ln -s /data/codex/bin/codex_bthid_keyboard /cache/bin/bthid_keyboard.codex-new-link 2>/dev/null && "
            "mv -f /cache/bin/bthid_keyboard.codex-new-link /cache/bin/bthid_keyboard 2>/dev/null || "
            "rm -f /cache/bin/bthid_keyboard.codex-new-link; "
            "/data/codex/bin/codex_webui 8080 >> /var/volatile/codex-init.log 2>&1 & "
            + WEBUI_HOLD_CLEAR
            + BTHID_KEYBOARD_START
            # codex_hubd: kill the running copy; its service loop starts the new one.
            + "killall codex_hubd 2>/dev/null || true; "
            "if [ -x /data/codex/hubd_service.sh ]; then /data/codex/hubd_service.sh >/dev/null 2>&1 & fi; "
            "sleep 1; "
            f"/data/codex/bin/codex_hbus {remote_quote(self.hub_id)} harmony.automation?discover "
            f"{discover_activity} >> /var/volatile/codex-init.log 2>&1 || true; "
            f"/data/codex/bin/codex_hbus {remote_quote(self.hub_id)} harmony.automation?discover "
            f"{discover_mqtt} >> /var/volatile/codex-init.log 2>&1 || true; "
            "ps | grep '[c]odex_webui' || true; ps | grep '[c]odex_bthid_keyboard' || true; ps | grep '[d]ropbear' || true; "
            "ps | grep '[a]tv_service.sh' || true"
        )
        print(self.run_remote(start, timeout=90).strip())

    def ensure_parent_dirs(self) -> None:
        dirs = sorted({c.dest.rsplit("/", 1)[0] for c in self.active_candidates()})
        cmd = "mkdir -p " + " ".join(remote_quote(d) for d in dirs)
        self.run_remote(cmd, timeout=30, quiet=True)

    def cloud_blocker_changed(self) -> bool:
        cloud = {"/opt/luaworks/tasks/connectserver/netservicestarter.lua", "/data/codex/cloud_blocker.conf"}
        return any(c.dest in cloud for c in self.active_candidates())

    def ssh_key_only_changed(self) -> bool:
        # Dropbear reads its flags when it starts: the hub's boot applies them.
        return any(c.dest == SSH_KEY_ONLY_CONF for c in self.active_candidates())

    def multi_remote_changed(self) -> bool:
        # hal starts once at boot (rcS), so only a reboot swaps it: needed when
        # the files change, or when the running hal isn't the one asked for.
        files = any(c.dest in (HAL_MULTI_DEST, MULTI_REMOTE_CONF) for c in self.active_candidates())
        if self.args.multi_remote not in ("on", "off") or self.hal_bound is None:
            return files
        return files or self.hal_bound != (self.args.multi_remote == "on")

    def two_screen_changed(self) -> bool:
        # As multi_remote_changed(): the files, or a running hal that isn't the one asked for.
        files = any(c.dest in (HAL_REMOTES_DEST, TWO_SCREEN_CONF) for c in self.active_candidates())
        if not self.args.two_screen or self.running_hal is None:
            return files
        running = self.running_hal_facts.get("gates", "")[:1] == "1"
        return files or running != (self.two_screen_wanted() == "on")

    def hal_setting_changed(self) -> bool:
        return self.multi_remote_changed() or self.two_screen_changed()

    def wanted_hal(self) -> str:
        if self.two_screen_wanted() == "on":
            return "two-screen"
        if self.usb_eth_hal_staged():
            return "USB Ethernet"
        if self.args.two_screen == "off" and self.running_hal_facts.get("multi") == "1" and not self.args.multi_remote:
            return "multi-remote"
        return "multi-remote" if self.args.multi_remote == "on" else "stock"

    def check_two_screen_loads(self) -> None:
        """Before a reboot into the two-screen hal: the copy must start on this
        hub. If it doesn't, the setting goes back to 0 and the hub stays up."""
        two_screen = self.two_screen_wanted() == "on"
        if not two_screen and not self.usb_eth_hal_staged():
            return
        key = "two_screen_load_check" if two_screen else "usb_eth_hal_load_check"
        out = self.run_remote(hal_load_check_command(), timeout=60, quiet=True)
        if "Usage:" in out and "rc=1" in out.split():
            kv(f"{key}=ok")
            return
        kv(f"{key}=failed")
        undo = f"echo 0 > {TWO_SCREEN_CONF}" if two_screen else f"rm -f {HAL_REMOTES_DEST}"
        self.run_remote(undo, timeout=30, quiet=True)
        undone = f"{TWO_SCREEN_CONF} was put back to 0" if two_screen else "it was removed"
        raise RuntimeError(
            f"the hub could not start {HAL_REMOTES_DEST} ({' '.join(out.split())[:200]!r}); "
            f"{undone} and the hub was not restarted"
        )

    def reboot_and_wait(self) -> None:
        self.check_two_screen_loads()
        self.run_remote("(/bin/sleep 2; /sbin/reboot || reboot) >/dev/null 2>&1 & echo rebooting", timeout=30, quiet=True)
        time.sleep(8)
        wait_for_port(self.args.hub_host, self.args.port, 180, "SSH")
        wait_for_port(self.args.hub_host, 8080, 180, "Web UI")
        if self.args.two_screen:
            self.verify_two_screen_after_reboot()
        else:
            self.verify_multi_remote_after_reboot()

    def verify_two_screen_after_reboot(self) -> None:
        want = self.two_screen_wanted() == "on"
        _, facts = self.probe_running_hal()
        gates = facts.get("gates", "")
        active = gates[:1] == "1"
        kv(f"two_screen_active={'yes' if active else 'no'}")
        kv(f"two_screen_gates={gates or 'none'}")
        serial = "1" if self.args.two_screen.startswith("serial") else "0"
        if active != want or (want and gates[2:3] != serial):
            info(
                "WARNING: the hub restarted but "
                + (f"runs the two-screen hal with gates {gates or 'none'}" if active else "does not run the two-screen hal")
                + "; see /var/volatile/codex-init.log on the hub"
            )

    def verify_multi_remote_after_reboot(self) -> None:
        if self.args.multi_remote not in ("on", "off"):
            return
        want = self.args.multi_remote == "on"
        bound = self.probe_hal_bound()
        kv(f"multi_remote_active={'yes' if bound else 'no'}")
        if bound != want:
            info(
                "WARNING: the hub restarted but still runs the " + ("stock" if want else "multi-remote")
                + " hal; see /var/volatile/codex-init.log on the hub"
            )

    def plugins_changed(self) -> bool:
        # The engine loads /pkg plugins once at start; only a reboot restarts it.
        return any(c.kind == "plugin" for c in self.active_candidates())

    def usb_net_module_names(self, actions: tuple[str, ...] = ("replace", "create")) -> set[str]:
        """Module names of the USB Ethernet modules this install writes."""
        return {
            c.dest[len(USB_NET_MODULES_DIR):-len(".ko")].replace("-", "_")
            for c in self.active_candidates()
            if c.action in actions and c.dest.startswith(USB_NET_MODULES_DIR) and c.dest.endswith(".ko")
        }

    def read_loaded_modules(self) -> None:
        """Note which modules are loaded, before anything is replaced (only
        when a USB Ethernet module is about to be)."""
        names = self.usb_net_module_names()
        if not names or self.loaded_modules is not None:
            return
        try:
            code, out, _err = self.run_remote_rc("cat /proc/modules", timeout=30)
        except (subprocess.TimeoutExpired, OSError):
            code, out = 1, ""
        # If the list can't be read, assume they are loaded: a needless
        # reboot beats a driver that silently stays old.
        self.loaded_modules = {line.split()[0] for line in out.splitlines() if line.strip()} if code == 0 else set(names)

    def usb_net_modules_changed(self) -> bool:
        """A replaced USB Ethernet module that was loaded takes effect only at
        the next boot: usb_eth_service.sh never reloads a module it finds
        loaded, and unloading one under a working cable would drop it. Uses
        the list read before the install (read_loaded_modules); without one,
        assume loaded."""
        names = self.usb_net_module_names()
        if not names:
            return False
        return self.loaded_modules is None or bool(names & self.loaded_modules)

    # ------------------------------------------------------- turn off / on

    def check_not_turned_off(self) -> None:
        out = self.run_remote(MELODIOUS_OFF_CHECK_CMD, timeout=30, quiet=True).strip()
        if out == "off":
            raise RuntimeError(MELODIOUS_OFF_REFUSAL)

    def run_turn_off_script(self, mode: str, *extra: str) -> dict[str, list[str]]:
        """Upload TURN_OFF_SCRIPT into volatile RAM, execute it, and parse key=value output."""
        self.run_remote(f"cat > {TURN_OFF_SCRIPT_PATH}", TURN_OFF_SCRIPT.encode("utf-8"), timeout=30, quiet=True)
        arg_str = " ".join([remote_quote(mode), *(remote_quote(a) for a in extra)])
        try:
            code, out, err = self.run_remote_rc(f"sh {TURN_OFF_SCRIPT_PATH} {arg_str}", timeout=120)
        finally:
            self.run_remote_rc(f"rm -f {TURN_OFF_SCRIPT_PATH}", timeout=30)
        values: dict[str, list[str]] = {}
        for line in out.splitlines():
            stripped = line.strip()
            key, sep, value = stripped.partition("=")
            if sep and key:
                values.setdefault(key, []).append(value)
                kv(stripped)
                if key == "warning":
                    info(f"WARNING: {value}")
        if "error" in values:
            raise RuntimeError(values["error"][0])
        if code != 0:
            raise RuntimeError(f"the turn-off helper exited with {code}: {err.strip()}")
        return values

    def bootstrap_gate_scripts(self, targets: list[str]) -> None:
        """Update older installs' text scripts/plugins to gate-aware versions
        (.codex-new + MD5 verify + webui-handoff-<stamp> backup, HANDOFF_KEEP=3)
        before writing /etc/melodious-off."""
        step("Bootstrapping gate-aware scripts for /etc/melodious-off")
        wanted = set(targets)
        candidates = [
            Candidate(dest, mode, kind, local=local)
            for dest, mode, kind, local in GATE_SCRIPT_SPECS
            if dest in wanted
        ]
        for cand in candidates:
            cand.prepare()
        self.candidates = candidates

        self.create_stage()
        self.upload_candidates()
        self.verify_stage_md5()
        self.probe_destinations()
        for cand in self.candidates:
            state = self.probe.get(cand.dest, {})
            exists = state.get("kind") == "regular"
            if exists and state.get("mode") == cand.mode and state.get("md5") == cand.md5:
                cand.action = "unchanged"
            elif exists:
                cand.action = "replace"
            else:
                cand.action = "create"
        self.ram_status()
        rollback_bytes = sum(
            int(self.probe[c.dest].get("size", "0")) for c in self.candidates if c.action == "replace"
        )
        if self.ram_free_bytes < rollback_bytes + RAM_MARGIN_BYTES:
            self.cleanup_stage()
            raise RuntimeError(
                f"free RAM {self.ram_free_bytes} < rollback copies + margin {rollback_bytes + RAM_MARGIN_BYTES}"
            )
        self.count_backup_generations()
        if not self.active_candidates():
            self.cleanup_stage()
            return
        try:
            self.stage_rollback_copies()
            self.create_handoff()
            self.prune_handoffs()
            self.ensure_parent_dirs()
            self.write_new_copies()
            self.install_sequence()
            self.verify_installed()
        except CapacityAbort as exc:
            self.cleanup_stage()
            raise RuntimeError(f"not enough free flash to bootstrap gate scripts: {exc}") from exc
        except InstallFailure as exc:
            self.rollback_changes(str(exc))
            raise RuntimeError(f"gate-script bootstrap failed and was rolled back: {exc}") from exc
        except Exception as exc:
            if self.new_copies or any(item["done"] for item in self.changed):
                self.rollback_changes(str(exc))
                raise RuntimeError(f"gate-script bootstrap failed and was rolled back: {exc}") from exc
            self.cleanup_stage()
            raise
        self.cleanup_stage()

    def wait_post_reboot_verify(
        self,
        before: dict[str, list[str]],
        verify_mode: str,
        *verify_args: str,
        wait_webui: bool = False,
    ) -> dict[str, list[str]]:
        """Wait for SSH (and Web UI if requested), confirm the reboot actually
        happened via boot_id/btime/uptime, and return the post-reboot probe."""
        time.sleep(8)
        wait_for_port(self.args.hub_host, self.args.port, 180, "SSH")
        after: dict[str, list[str]] = {}
        confirmed = False
        for attempt in range(15):
            try:
                after = self.run_turn_off_script(verify_mode, *verify_args)
            except Exception:
                if attempt == 14:
                    raise
                time.sleep(2)
                continue
            if boot_changed(before, after):
                confirmed = True
                break
            time.sleep(2)
        kv(f"reboot_confirmed={'yes' if confirmed else 'no'}")
        if not confirmed:
            raise RuntimeError(
                "the hub did not restart (boot_id, btime, and uptime did not reset); refusing to report success"
            )
        if wait_webui:
            wait_for_port(self.args.hub_host, 8080, 180, "Web UI")
            if after.get("active_on") != ["yes"]:
                after = self.run_turn_off_script(verify_mode, *verify_args)
        return after

    def turn_off(self) -> int:
        step("Checking SSH")
        identity = self.run_remote("id; uname -a", timeout=30)
        print(identity.strip())
        krel = re.search(r"\bLinux\s+\S+\s+(\d+)\.", identity)
        self.is_kernel6 = bool(krel and int(krel.group(1)) >= 6)

        step("Checking preflight gates for turning Melodious off")
        extra = ("--force",) if self.args.force else ()
        before = self.run_turn_off_script("check", *extra)
        if before.get("active_off") == ["yes"]:
            step("Done")
            info("Melodious is already off on this hub.")
            return 0
        if self.args.preflight_only:
            step("Done")
            info("Preflight only: nothing was changed.")
            return 0
        if not self.args.no_prompt:
            info("The hub goes back to Logitech's cloud and the Harmony app. Melodious stops running.")
            answer = input(
                "EXPERIMENTAL, not validated on live hardware. Turn Melodious off and restart the hub? [y/N]: "
            ).strip().lower()
            if answer not in ("y", "yes"):
                info("Nothing was changed.")
                return 1

        if before.get("bootstrap_needed") == ["yes"]:
            self.bootstrap_gate_scripts(before.get("bootstrap_target", []))

        step("Turning Melodious off")
        applied = self.run_turn_off_script("apply", *extra)
        if applied.get("result") != ["off"]:
            raise RuntimeError("the turn-off helper did not confirm /etc/melodious-off")

        wifi_ip = (applied.get("wifi_ip") or [""])[0].strip()
        wired_ips = [ip.strip() for ip in applied.get("wired_ip", []) if ip.strip()]
        switched_to_wifi = False
        step("Restarting the hub")
        self.run_remote("(/bin/sleep 2; /sbin/reboot || reboot) >/dev/null 2>&1 & echo rebooting", timeout=30, quiet=True)
        if self.args.hub_host in wired_ips and wifi_ip and wifi_ip != self.args.hub_host:
            kv(f"post_reboot_host={wifi_ip}")
            info(
                f"Connected over USB Ethernet ({self.args.hub_host}); USB Ethernet stays off after the restart, "
                f"so waiting for SSH on Wi-Fi IP {wifi_ip}."
            )
            self.args.hub_host = wifi_ip
            switched_to_wifi = True

        step("Checking the hub after the restart")
        after = self.wait_post_reboot_verify(applied, "verify-off")
        if after.get("active_off") != ["yes"]:
            reasons = (after.get("still_active") or ["unknown"])[0]
            raise RuntimeError(f"after the restart some of Melodious is still active ({reasons})")

        step("Done")
        info("Melodious is off (/etc/melodious-off): stock hal and Logitech's cloud tasks run; Melodious services, plugins, and restrictions are off.")
        if switched_to_wifi:
            info(f"Hub Wi-Fi IP: {wifi_ip}")
        info("Next, open the Harmony app on the same Wi-Fi network and Sync the hub to 100%.")
        info("The Harmony app's cloud setup replaces local-only devices and activities.")
        if after.get("internet_route") == ["no"]:
            info("The hub has no internet route yet; it gets one as soon as Wi-Fi DHCP finishes.")
        info("To turn Melodious back on later, run this installer with --turn-on.")
        return 0

    def turn_on(self) -> int:
        step("Checking SSH")
        identity = self.run_remote("id; uname -a", timeout=30)
        print(identity.strip())
        krel = re.search(r"\bLinux\s+\S+\s+(\d+)\.", identity)
        self.is_kernel6 = bool(krel and int(krel.group(1)) >= 6)

        step("Checking preflight gates for turning Melodious on")
        before = self.run_turn_off_script("check-on")
        expected_hal = (before.get("expected_hal") or ["stock"])[0]
        if before.get("already_on") == ["yes"]:
            step("Done")
            info("Melodious is already on.")
            return 0
        if self.args.preflight_only:
            step("Done")
            info("Preflight only: nothing was changed.")
            return 0
        if not self.args.no_prompt:
            info("Melodious will start again at boot, with the cloud blocker and your saved settings restored.")
            answer = input(
                "EXPERIMENTAL, not validated on live hardware. Turn Melodious back on and restart the hub? [y/N]: "
            ).strip().lower()
            if answer not in ("y", "yes"):
                info("Nothing was changed.")
                return 1

        step("Turning Melodious on")
        applied = self.run_turn_off_script("apply-on")
        if applied.get("result") != ["on"]:
            raise RuntimeError("the turn-on helper did not confirm removing /etc/melodious-off")
        expected_hal = (applied.get("expected_hal") or [expected_hal])[0]

        step("Restarting the hub")
        self.run_remote("(/bin/sleep 2; /sbin/reboot || reboot) >/dev/null 2>&1 & echo rebooting", timeout=30, quiet=True)

        step("Checking the hub after the restart")
        expected_md5 = (
            HAL_REMOTES_MD5
            if expected_hal == "two-screen"
            else (HAL_MULTI_MD5 if expected_hal == "multi-remote" else "")
        )
        verify_args = (expected_hal, expected_md5) if expected_md5 else (expected_hal,)
        after = self.wait_post_reboot_verify(applied, "verify-on", *verify_args, wait_webui=True)
        if after.get("active_on") != ["yes"]:
            reasons = (after.get("missing_on") or ["unknown"])[0]
            raise RuntimeError(f"after the restart Melodious did not come back cleanly ({reasons})")

        step("Done")
        info(f"Melodious is back on (hal: {expected_hal}).")
        info(f"Web UI: http://{self.args.hub_host}:8080/")
        return 0

    def trim_breadcrumb_log(self) -> str:
        """#575: run TRIM_BREADCRUMB_COMMAND as this installer's first hub
        command and say what it freed. Never fatal: a hub whose trim fails
        is measured as it is, and the installed breadcrumb itself then
        refuses every append until its cap holds (fail closed)."""
        try:
            code, out, _ = self.run_remote_rc(TRIM_BREADCRUMB_COMMAND, timeout=240)
        except subprocess.TimeoutExpired:
            info("could not trim an oversized last-boot.log (timed out); continuing")
            return ""
        if code != 0:
            info(f"could not trim an oversized last-boot.log (exit {code}); continuing")
            return ""
        freed = out.strip()
        if freed:
            info(freed)
        return freed

    def run(self) -> int:
        # #575: the very first hub command trims an oversized last-boot.log
        # (an rc1 hub's untrimmed breadcrumb), before flash is measured and
        # before anything is staged: a hub that has been rebooting every few
        # minutes is repaired inside the one uptime window this run has.
        freed = self.trim_breadcrumb_log()
        step("Checking SSH")
        identity = self.run_remote("id; uname -a", timeout=30)
        print(identity.strip())
        krel = re.search(r"\bLinux\s+\S+\s+(\d+)\.", identity)
        self.is_kernel6 = bool(krel and int(krel.group(1)) >= 6)
        if self.run_remote("if [ -f /var/k6-data-unavailable ]; then echo recovery; fi",
                           timeout=30).strip() == "recovery":
            fail("The hub is in data recovery mode. Fix persistent storage before installing Melodious.")
        self.check_not_turned_off()

        step("Resolving hub id")
        self.resolve_hub_id()
        self.check_two_screen()
        self.check_multi_remote_off()
        self.usb_eth = self.usb_eth_on()

        step("Building candidate inventory")
        self.build_inventory()
        info(f"candidates={len(self.candidates)} (codex_webui installed last)")

        self.scan_harmony_ng()
        self.sweep_cache_stages()
        self.create_stage()
        self.upload_flash_helper()

        if not self.args.preflight_only:
            self.clean_harmony_ng()
        self.probe_destinations()
        self.apply_upgrade_gates()
        self.plan_dropbear_link()
        # #453: RAM is measured, and where the candidates and rollback copies
        # are staged is chosen, before a single candidate byte is uploaded.
        # The old order uploaded every candidate into /var/volatile first and
        # only then checked RAM, which is how a 32 MB hub stalled mid-upload.
        self.ram_status()
        self.measure_flash()
        self.drop_usb_eth_hal_without_room()
        self.measure_cache()
        self.scan_root_tool_leftovers()
        self.scan_extender_package()
        self.scan_held_open()

        self.count_backup_generations()
        self.compute_handoff_estimate()
        self.scan_legacy_cleanup()
        if self.verdict == VERDICT_CONFIG_UNCERTAIN:
            self.render_preflight_report()
            self.cleanup_stage()
            return 2

        self.build_plans()
        if not self.args.preflight_only and self.legacy_items:
            # Dead legacy data goes first, automatically; capacity is judged
            # only on what is free afterwards.
            self.clean_legacy_data()
            self.build_plans()
        if not self.args.preflight_only and self.plan_needs_prune:
            # Low-flash only (#411): the sequential plan fits only with the
            # space older backup generations free. Prune to the newest
            # generation of each kind (told, logged), then re-measure and
            # re-plan on the measured flash before deciding.
            self.prune_backups_to_one()
            self.build_plans()
        self.plan_placement()
        self.decide_verdict()
        self.render_preflight_report()

        if self.args.preflight_only:
            self.cleanup_stage()
            return 0 if self.verdict == VERDICT_ALLOWED else 2

        if self.verdict != VERDICT_ALLOWED:
            self.cleanup_stage()
            info("normal mode aborted before installing (dead legacy data, if any, was already removed)")
            return 2

        if not self.active_candidates():
            self.cleanup_stage()
            if self.hal_setting_changed() and not self.args.no_apply_cloud_restart:
                # The files match, but the running hal isn't the one asked for.
                step("Restarting the hub")
                info("The files already match; rebooting the hub so it starts the " + self.wanted_hal() + " hal.")
                self.reboot_and_wait()
                step("Done")
                info(
                    "The hub already matched this payload; it was restarted to apply the "
                    + ("two-screen" if self.args.two_screen else "multi-remote")
                    + " setting."
                )
                return 0
            step("Done")
            info("The hub already matches this payload; nothing was installed or restarted.")
            return 0

        if not self.args.no_apply_cloud_restart:
            self.read_loaded_modules()
        self.hold_webui_supervision()
        try:
            self.ensure_parent_dirs()
            for index, batch in enumerate(self.batches):
                self.install_batch(index, batch, self.batch_placements[index])
            if self.install_mode == "sequential" and not self.handoff_on_flash:
                self.persist_ram_handoff()
        except CapacityAbort as exc:
            self.verdict = VERDICT_CAPACITY
            self.capacity_stage = "phase1"
            self.verdict_reasons.append(str(exc))
            kv(f"verdict_reason={exc}")
            self.render_verdict()
            self.clear_webui_supervision_hold()
            self.cleanup_stage()
            return 2
        except InstallFailure as exc:
            rb_failed = ""
            try:
                self.rollback_changes(str(exc))
            except RuntimeError as rb_exc:
                rb_failed = str(rb_exc)
            # Services a tier-2 step stopped (codex_webui) start again even
            # when the rollback could not finish: a hub with its web UI
            # running can be repaired from the web UI.
            self.restart_after_rollback()
            self.clear_webui_supervision_hold()
            if rb_failed:
                fail(rb_failed)
            fail(f"install failed and was rolled back: {exc}")
        except Exception as exc:
            # Transport-level failures (subprocess.TimeoutExpired, OSError,
            # anything else mid-install) must reach the same rollback
            # decision, never escape past it into blanket staging cleanup.
            if self.new_copies or any(item["done"] for item in self.changed):
                rb_failed = ""
                try:
                    self.rollback_changes(str(exc))
                except RuntimeError as rb_exc:
                    rb_failed = str(rb_exc)
                self.restart_after_rollback()
                self.clear_webui_supervision_hold()
                if rb_failed:
                    fail(rb_failed)
                fail(f"install failed and was rolled back: {exc}")
            self.clear_webui_supervision_hold()
            self.cleanup_stage()
            raise

        try:
            self.post_install_wiring()
            self.convert_legacy_plugins()
            step("Restarting services")
            self.start_services()
        except Exception as exc:
            # Wiring/start failures after destinations were replaced must
            # reverse-roll back; the rollback material stays intact.
            try:
                self.rollback_changes(f"post-install wiring/start failed: {exc}")
                self.start_services()
            except RuntimeError as rb_exc:
                fail(str(rb_exc))
            fail(f"post-install wiring/start failed and changes were rolled back: {exc}")
        try:
            wait_for_port(self.args.hub_host, 8080, 60, "Web UI")
        except Exception as exc:
            try:
                self.rollback_changes(f"smoke test failed: {exc}")
                self.start_services()
            except RuntimeError as rb_exc:
                fail(str(rb_exc))
            fail(f"smoke test failed and changes were rolled back: {exc}")

        self.retire_legacy_daemons()

        self.report_flash_after_install()
        self.cleanup_stage()

        if not self.args.no_apply_cloud_restart:
            cloud, plugins, hal = self.cloud_blocker_changed(), self.plugins_changed(), self.hal_setting_changed()
            usb_net = not (cloud or plugins or hal) and self.usb_net_modules_changed()
            ssh = self.ssh_key_only_changed()
        else:
            cloud = plugins = hal = usb_net = ssh = False
        if cloud or plugins or hal or usb_net or ssh:
            step("Restarting the hub")
            if cloud:
                info("Rebooting the hub so Logitech cloud services restart in blocked mode.")
            elif plugins:
                info("Rebooting the hub so its engine loads the updated plugins.")
            elif usb_net:
                info("Rebooting the hub so it loads the updated USB Ethernet driver.")
            elif ssh and not hal:
                info("Rebooting the hub so SSH starts with the new key-only setting.")
            else:
                info("Rebooting the hub so it starts the " + self.wanted_hal() + " hal.")
            self.reboot_and_wait()

        step("Done")
        if self.first_install:
            info("Install finished as a first install (configuration written).")
        elif self.args.clean_install:
            info("Install finished in explicit clean-install mode (configuration regenerated).")
        else:
            info("Install finished in default upgrade mode (existing configuration preserved where applicable).")
        if self.args.no_apply_cloud_restart and self.usb_net_module_names(("replace",)):
            info("A USB Ethernet driver was updated: if USB Ethernet is in use, reboot the hub to load it.")
        info("Persistent paths were mutated only after preflight ALLOWED; staging was volatile until then.")
        info(f"Web UI: http://{self.args.hub_host}:8080/")
        info("Web UI authentication: disabled")
        if not self.args.skip_cloud_suppression:
            info("Cloud blocker: enabled" + (" and applied" if self.cloud_blocker_changed() else " (unchanged)"))
        if self.args.multi_remote:
            info(
                "Multiple remotes of one model: "
                + ("on (remotes without a screen)" if self.args.multi_remote == "on" else "off")
                + (" and applied" if self.multi_remote_changed() else " (unchanged)")
            )
        if self.args.ssh_key_only:
            info(
                "Key-only SSH: "
                + ("on (password logins refused, root included)" if self.args.ssh_key_only == "on" else "off (password logins allowed)")
                + (" and applied" if self.ssh_key_only_changed() and not self.args.no_apply_cloud_restart
                   else " (unchanged)" if not self.ssh_key_only_changed()
                   else "; it applies when the hub restarts")
            )
            if self.args.ssh_key_only == "on":
                info("Keep your SSH key safe: with key-only SSH, a lost key leaves only the root tool to get back in (docs/SECURITY.md).")
        if self.args.two_screen:
            info(
                "Two remotes with a screen: "
                + {"on": "on", "once": "on for one boot", "serial": "on, serial mode",
                   "serial-once": "on for one boot, serial mode", "off": "off"}[self.args.two_screen]
                + (" and applied" if self.two_screen_changed() else " (unchanged)")
            )
        info("If IR commands do not work, update /data/codex/hub_id with the correct hub id and restart codex_webui.")
        return 0


class InstallFailure(RuntimeError):
    """Failure after persistent changes began; requires rollback."""


class CapacityAbort(RuntimeError):
    """Phase 1 could not write a new copy; every copy was removed, nothing live changed."""


def parse_args(argv: list[str]) -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description=(
            "Install or upgrade Harmony Hub Control on an already rooted "
            "Harmony Hub over SSH. Default mode is upgrade and preserves "
            "existing configuration. Use --clean-install for an explicit clean "
            "install that regenerates configuration. Use --preflight-only to "
            "stage candidates in private volatile storage, verify MD5 hashes, "
            "compare with the hub, and print a terminal verdict with zero persistent "
            "writes and no service actions."
        ),
    )
    parser.add_argument("--hub-host", "--host", dest="hub_host", default="", help="Harmony Hub IP address or hostname")
    parser.add_argument("--key-path", default="", help="SSH private key for root login; defaults to ~/.ssh/harmony_owner_*")
    parser.add_argument("--port", type=int, default=22, help="SSH port")
    parser.add_argument("--ssh-user", default="root", help="SSH username")
    parser.add_argument("--hub-id", default="", help="Hub ID from the root tool output")
    parser.add_argument("--dropbearmulti", default="", help="Local dropbearmulti file (the offline fallback); default: fetch the pinned build from this release")
    parser.add_argument("--dropbear-release", default="", help="Release tag to fetch Dropbear from, e.g. v2.6.0; default: this hub zip's version")
    parser.add_argument("--mqtt-broker", default=None, help="MQTT broker host/IP; leave blank to disable MQTT")
    parser.add_argument("--mqtt-port", type=int, default=None, help="MQTT broker port")
    parser.add_argument("--mqtt-user", default=None, help="MQTT username")
    parser.add_argument("--mqtt-password", default=None, help="MQTT password (never printed in preflight or logs)")
    parser.add_argument("--mqtt-base-topic", default=None, help="MQTT base topic")
    parser.add_argument("--mqtt-discovery-prefix", default=None, help="Home Assistant MQTT discovery prefix")
    parser.add_argument("--mqtt-client-id", default=None, help="MQTT client ID")
    parser.add_argument("--mqtt-disabled", action="store_true", default=None, help="Install with MQTT disabled")
    parser.add_argument(
        "--skip-cloud-suppression",
        action="store_true",
        help=(
            "Do not replace netservicestarter.lua (with --clean-install, also write the cloud blocker as off). "
            "This does not undo an existing install; use --turn-off for that"
        ),
    )
    parser.add_argument(
        "--turn-off",
        action="store_true",
        help=(
            "EXPERIMENTAL (not yet validated on live hardware): turn Melodious off via "
            "/etc/melodious-off and restart the hub so Logitech's cloud and the Harmony app "
            "can manage it again. Keeps Melodious's files, configs, and root SSH intact; "
            "supports --preflight-only"
        ),
    )
    parser.add_argument(
        "--turn-on",
        action="store_true",
        help=(
            "EXPERIMENTAL (not yet validated on live hardware): turn Melodious back on by "
            "removing /etc/melodious-off and restarting the hub, restoring the cloud "
            "blocker and saved settings; supports --preflight-only"
        ),
    )
    parser.add_argument(
        "--force",
        action="store_true",
        help="With --turn-off, bypass preflight refusals for duplicate remotes, missing Wi-Fi config, or a local-account hub",
    )
    parser.add_argument(
        "--i-understand-experimental",
        action="store_true",
        help=(
            "With --turn-off/--turn-on, acknowledge the EXPERIMENTAL warning that turning "
            "Melodious off/on has not been validated on live hardware; required for "
            "--no-prompt (scripted) runs"
        ),
    )
    parser.add_argument("--no-apply-cloud-restart", action="store_true", help="Do not reboot after the Logitech cloud blocker files, engine plugins or multi-remote setting change")
    parser.add_argument(
        "--ssh-key-only",
        choices=("on", "off"),
        default=None,
        help=(
            "'on' starts the hub's SSH server for key logins only (Dropbear -s -g, root included), "
            "kept in /data/codex/ssh_key_only.conf across reboots and updates; 'off' allows password "
            "logins again. Omitted: unchanged (password logins allowed on a new install). With 'on', "
            "a lost key leaves only the root tool to get back in. See docs/SECURITY.md"
        ),
    )
    parser.add_argument(
        "--multi-remote",
        choices=("on", "off", "force-off"),
        default=None,
        help=(
            "Let the hub keep several remotes without a screen of the same model (they share one "
            "button setup); 'off' restores the stock one-remote-per-model rule. 'force-off' does "
            "that without asking the radio first, for a radio that stopped answering. Omitted: "
            "unchanged. See docs/MULTI_REMOTE.md"
        ),
    )
    parser.add_argument(
        "--two-screen",
        choices=(*TWO_SCREEN_SETTINGS, "off", "force-off"),
        default=None,
        help=(
            "Let the hub keep and serve two remotes with a screen at once (experimental). 'once' "
            "runs it for the next boot only; 'serial' / 'serial-once' use the fallback mode that "
            "serves one remote's message at a time; 'off' (or 'force-off', which is the same here: "
            "nothing is asked of the radio) restores the stock hal. Omitted: unchanged. "
            "See docs/TWO_SCREEN_REMOTES.md"
        ),
    )
    parser.add_argument(
        "--ntp-server",
        default=None,
        help=(
            "Custom NTP servers the hub sets its clock from, instead of the default public ones: "
            "up to 3 host names or IPv4 addresses, comma separated (e.g. ntp.example.com). When "
            "set, only these are asked. \"\" goes back to the defaults. Omitted: unchanged"
        ),
    )
    parser.add_argument("--no-prompt", action="store_true", help="Fail instead of asking for missing required values")
    parser.add_argument(
        "--remove-root-tool-leftovers",
        action="store_true",
        help=(
            "Accepted for compatibility; no longer needed. Dead legacy data (harmony-hub-root's "
            "leftovers and the other positively identified classes) is removed automatically "
            "before the capacity check"
        ),
    )
    parser.add_argument(
        "--skip-flash-check",
        action="store_true",
        help=(
            "Install even when the measured free flash looks too small; the install still stops "
            "with no live changes if flash fills up"
        ),
    )
    parser.add_argument(
        "--preflight-only",
        action="store_true",
        help=(
            "Volatile preflight only: upload candidates into a private "
            "/var/volatile/codex-install-* tree, verify nonsensitive MD5 "
            "hashes, compare them with the hub's current files, check RAM "
            "for rollback copies and free flash for the changed files, and "
            "print inventory plus a terminal verdict (ALLOWED or BLOCKED_*). "
            "Performs no persistent writes, pruning, handoff, installs, "
            "restarts, or other service actions."
        ),
    )
    parser.add_argument(
        "--clean-install",
        action="store_true",
        help=(
            "Explicit clean install: regenerate configuration candidates. "
            "Default when this flag is omitted is upgrade, which preserves "
            "existing configuration unless a candidate explicitly replaces it."
        ),
    )
    args = parser.parse_args(argv)
    # force-off is off without the radio check (check_multi_remote_off()).
    args.multi_remote_force = args.multi_remote == "force-off"
    if args.multi_remote_force:
        args.multi_remote = "off"
    if args.two_screen == "force-off":
        args.two_screen = "off"
    args.ntp_servers = None if args.ntp_server is None else parse_ntp_servers(args.ntp_server)
    return args


def validate_mode_args(args: argparse.Namespace) -> None:
    if args.turn_off and args.turn_on:
        raise RuntimeError("--turn-off and --turn-on cannot be used together")
    if args.force and not args.turn_off:
        raise RuntimeError("--force can only be used with --turn-off")
    if args.i_understand_experimental and not (args.turn_off or args.turn_on):
        raise RuntimeError("--i-understand-experimental can only be used with --turn-off or --turn-on")
    if args.turn_off or args.turn_on:
        flag = "--turn-off" if args.turn_off else "--turn-on"
        if args.clean_install:
            raise RuntimeError(f"{flag} cannot be combined with --clean-install")
        if args.no_apply_cloud_restart:
            raise RuntimeError(f"{flag} cannot be combined with --no-apply-cloud-restart")


def warn_and_gate_experimental(args: argparse.Namespace) -> None:
    """Print the EXPERIMENTAL banner before any action, and in non-interactive
    runs require the explicit acknowledgment flag so the warning can never be
    silently bypassed. --preflight-only prints the banner without the ack."""
    warn_experimental_turn_off_on()
    if args.no_prompt and not args.preflight_only and not args.i_understand_experimental:
        flag = "--turn-off" if args.turn_off else "--turn-on"
        raise RuntimeError(
            f"{flag} is experimental and has not been validated on live hardware; "
            "non-interactive runs must pass --i-understand-experimental to acknowledge the warning"
        )


def main(argv: list[str]) -> int:
    installer: Installer | None = None
    try:
        args = parse_args(argv)
        validate_mode_args(args)
        if args.turn_off or args.turn_on:
            warn_and_gate_experimental(args)
        args.hub_host = prompt_if_missing(args.hub_host, "Harmony hub IP address", True, args.no_prompt)

        if not args.key_path:
            default_key = resolve_default_key_path()
            if default_key:
                args.key_path = str(default_key)
                info(f"using SSH key {args.key_path}")
        args.key_path = prompt_if_missing(args.key_path, "SSH private key path for root login", True, args.no_prompt)
        key_path = Path(args.key_path).expanduser()
        if not key_path.is_file():
            raise RuntimeError(f"SSH key not found: {key_path}")
        args.key_path = str(key_path)
        if args.turn_off:
            installer = Installer(args)
            return installer.turn_off()
        if args.turn_on:
            installer = Installer(args)
            return installer.turn_on()
        mqtt_cli_supplied = any(
            value is not None
            for value in (
                args.mqtt_broker,
                args.mqtt_port,
                args.mqtt_user,
                args.mqtt_password,
                args.mqtt_base_topic,
                args.mqtt_discovery_prefix,
                args.mqtt_client_id,
                args.mqtt_disabled,
            )
        )
        if not args.no_prompt and args.mqtt_broker is None and args.mqtt_disabled is None:
            if args.clean_install:
                args.mqtt_broker = input("MQTT broker host/IP (blank to disable MQTT for now): ").strip()
                if not args.mqtt_broker:
                    args.mqtt_disabled = True
                # Only a nonblank broker counts as an explicit MQTT choice;
                # a blank answer must never mark MQTT as explicitly supplied.
                mqtt_cli_supplied = bool(args.mqtt_broker)
            else:
                # Default upgrade: never prompt into the MQTT configuration and
                # never regenerate it; the existing /data/codexmqtt/config.json
                # is preserved unless explicit MQTT arguments are supplied.
                args.mqtt_disabled = True
        if not args.no_prompt and args.mqtt_broker:
            if args.mqtt_user is None:
                args.mqtt_user = input("MQTT username (blank if none): ").strip()
            if args.mqtt_password is None:
                args.mqtt_password = getpass.getpass("MQTT password (blank if none): ")
        args.mqtt_explicit_supplied = mqtt_cli_supplied

        # Defaults for MQTT fields never supplied; build_mqtt_config handles empties.
        for field in ("mqtt_broker", "mqtt_user", "mqtt_password", "mqtt_base_topic", "mqtt_discovery_prefix", "mqtt_client_id"):
            if getattr(args, field) is None:
                setattr(args, field, {
                    "mqtt_base_topic": "harmony/hub",
                    "mqtt_discovery_prefix": "homeassistant",
                    "mqtt_client_id": "harmony-local-mqtt",
                }.get(field, ""))
        if args.mqtt_port is None:
            args.mqtt_port = 1883
        if args.mqtt_disabled is None:
            args.mqtt_disabled = False

        installer = Installer(args)
        return installer.run()
    except KeyboardInterrupt:
        if installer is not None and installer.stage and not installer.preserve_stage:
            try:
                installer.cleanup_stage()
            except Exception:
                pass
        fail("cancelled")
    except Exception as exc:
        # Always remove the owned volatile staging tree unless the rollback is
        # incomplete and the tree is deliberately preserved for manual recovery.
        if installer is not None and installer.stage and not installer.preserve_stage:
            try:
                installer.cleanup_stage()
            except Exception:
                pass
        fail(str(exc))
    return 1


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
