#!/usr/bin/env python3
"""Tests for build/kernel6-sprint1/tools/build_slim_root.py.

  python3 build/kernel6-sprint1/tests/test_build_slim_root.py

The synthetic tests need no hub and no network. The real-backup tests run
only when a hub flash backup is found beside the repo (or $HUB_MTD3_BACKUP
names an mtd3.bin), and the build-slim-root.sh comparison only when
$SLIM_ROOT_SH_OUTPUT names an image that script built from the same backup.
"""

from __future__ import annotations

import hashlib
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve()
REPO = HERE.parents[3]
sys.path.insert(0, str(HERE.parents[1] / "tools"))
import build_slim_root as bsr  # noqa: E402

BUSYBOX = REPO / "third_party/busybox-1.37.0/busybox"
APPLETS = REPO / "third_party/busybox-1.37.0/applets.txt"
OVERLAY = REPO / "build/kernel6-sprint1/slim-root-files"
PIN = REPO / "build/pins/busybox"


def stock_tree() -> bsr.Node:
    root = bsr.Node("dir", 0o755)

    def add(path: str, data: bytes = b"x", mode: int = 0o755) -> bsr.Node:
        parent = root.ensure_dir(str(Path(path).parent).replace(os.sep, "/"))
        node = bsr.Node("file", mode)
        node.data = data
        parent.children[Path(path).name] = node
        return node

    add("/bin/busybox", b"stock busybox 1.13")
    init = bsr.Node("symlink", 0o777)
    init.target = "../bin/busybox"
    root.ensure_dir("/sbin").children["init"] = init
    sh = bsr.Node("symlink", 0o777)
    sh.target = "busybox"
    root.get("/bin").children["sh"] = sh
    add("/etc/init.d/rcS")
    add("/etc/modules", b"athrs_gmac\n")
    add("/etc/modules.wlan", b"ath_dev\n")
    add("/usr/bin/hal", b"hal")
    add("/usr/bin/netmonitor")
    add("/usr/bin/watchdog")
    add("/usr/bin/usbhid", b"stock usbhid")
    add("/usr/sbin/bluetoothd")
    add("/usr/sbin/bccmd")
    add("/usr/sbin/hciattach")
    add("/usr/sbin/hciconfig")
    add("/usr/sbin/wpa_cli")
    add("/usr/sbin/wpa_supplicant", b"stock wpa")
    add("/lib/modules/2.6.31-g89d565c/ath.ko", b"module")
    add("/lib/libc.so.6", b"libc")
    add("/opt/luaworks/works/usbmgr.lua", b"os.execute('killall usbhid')")
    add("/opt/luaworks/luaworks", b"lua engine")
    add("/lib/firmware/csr8811-a08.psr", b"psr")
    dev = root.ensure_dir("/dev")
    console = bsr.Node("chrdev", 0o600)
    console.rdev = (5 << 8) | 1
    dev.children["console"] = console
    marker = add("/usr/share/stock-only-marker", b"from the owner's own backup")
    return root


def fake_elf_with_needed(lib: str) -> bytes:
    """A minimal ELF32 big-endian image with one DT_NEEDED entry."""
    names = b"\x00" + lib.encode() + b"\x00"
    phoff, phnum, phentsize = 52, 2, 32
    dyn_off = phoff + phnum * phentsize
    strtab_off = dyn_off + 3 * 8
    load_vaddr = 0x10000
    out = bytearray(strtab_off + len(names))
    out[:4] = b"\x7fELF"
    out[4], out[5], out[6] = 1, 2, 1  # 32-bit, big-endian, current
    struct.pack_into(">HHIIIIIHHHHHH", out, 16, 3, 8, 1, 0, phoff, 0, 0,
                     52, phentsize, phnum, 0, 0, 0)
    # PT_LOAD covering the whole file, then PT_DYNAMIC.
    struct.pack_into(">IIIIIIII", out, phoff, 1, 0, load_vaddr, load_vaddr,
                     len(out), len(out), 5, 0x1000)
    struct.pack_into(">IIIIIIII", out, phoff + phentsize, 2, dyn_off,
                     load_vaddr + dyn_off, load_vaddr + dyn_off, 24, 24, 4, 4)
    struct.pack_into(">iI", out, dyn_off, 1, 1)                       # DT_NEEDED
    struct.pack_into(">iI", out, dyn_off + 8, 5, load_vaddr + strtab_off)  # DT_STRTAB
    struct.pack_into(">iI", out, dyn_off + 16, 0, 0)                  # DT_NULL
    out[strtab_off: strtab_off + len(names)] = names
    return bytes(out)


class SlimRootBuilderTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = Path(self.tmp.name)

    def tearDown(self):
        self.tmp.cleanup()

    def build(self, root: bsr.Node, **kw) -> dict:
        stock = self.dir / "mtd3.bin"
        stock.write_bytes(bsr.write_squashfs(root, max_bytes=64 * 1024 * 1024))
        out = self.dir / "layout-r-work" / "slim-root-extra.sqfs"
        kw.setdefault("busybox_pin_path", PIN)
        return bsr.build_slim_root(stock, BUSYBOX, APPLETS, OVERLAY, out, **kw)

    def test_builds_slim_root_from_synthetic_stock(self):
        result = self.build(stock_tree())
        self.assertLessEqual(result["size"], bsr.MAX_BYTES)
        image = Path(result["out"]).read_bytes()
        self.assertEqual(hashlib.sha256(image).hexdigest(), result["sha256"])
        self.assertEqual(Path(result["out"] + ".sha256").read_text().strip(),
                         result["sha256"])
        root = bsr.read_squashfs(image)
        manifest = bsr.tree_manifest(root)
        self.assertNotIn("/lib/modules/2.6.31-g89d565c/ath.ko", manifest)
        self.assertNotIn("/usr/sbin/wpa_supplicant", manifest)
        self.assertEqual(manifest["/usr/bin/usbhid"],
                         ("symlink", 0o777, "/data/codex/bin/melodious-usbd"))
        self.assertEqual(root.get("/bin/busybox").data, BUSYBOX.read_bytes())
        self.assertEqual(root.get("/usr/share/stock-only-marker").data,
                         b"from the owner's own backup")
        self.assertEqual(result["removed_bytes"], len(b"module") + len(b"stock wpa"))
        self.assertEqual(result["dev_nodes"], 1)
        # Every applet in the list resolves to the one BusyBox.
        applets = [ln.strip() for ln in APPLETS.read_text().splitlines() if ln.strip()]
        self.assertEqual(len(applets), result["applets_added"] + result["applets_kept"])
        for rel in applets:
            self.assertEqual(bsr._resolve(root, rel), "/bin/busybox", rel)

    @unittest.skipUnless(shutil.which("mksquashfs"), "mksquashfs not available")
    def test_reads_legacy_lzma_stock_made_by_mksquashfs(self):
        src = self.dir / "stock-root"
        tree = stock_tree()
        for path, node in tree.walk():
            if path == "/":
                continue
            dest = src / path.lstrip("/")
            if node.kind == "dir":
                dest.mkdir(parents=True, exist_ok=True)
            elif node.kind == "file":
                dest.parent.mkdir(parents=True, exist_ok=True)
                dest.write_bytes(node.data)
            elif node.kind == "symlink":
                dest.parent.mkdir(parents=True, exist_ok=True)
                dest.symlink_to(node.target)
        pseudo = self.dir / "pseudo.txt"
        pseudo.write_text("dev/console c 600 0 0 5 1\n")
        stock = self.dir / "mtd3-legacy.sqfs"
        subprocess.run(["mksquashfs", str(src), str(stock), "-b", "131072",
                        "-comp", "lzma", "-noappend", "-all-root", "-no-xattrs",
                        "-no-exports", "-processors", "1", "-pf", str(pseudo)],
                       check=True, capture_output=True)
        out = self.dir / "slim-root-extra.sqfs"
        result = bsr.build_slim_root(stock, BUSYBOX, APPLETS, OVERLAY, out,
                                     busybox_pin_path=PIN)
        root = bsr.read_squashfs(Path(result["out"]).read_bytes())
        self.assertEqual(root.get("/bin/busybox").data, BUSYBOX.read_bytes())
        self.assertEqual(root.get("/dev/console").kind, "chrdev")

    def test_wrong_firmware_is_refused_before_any_write(self):
        root = stock_tree()
        del root.get("/lib/modules").children["2.6.31-g89d565c"]
        stock = self.dir / "mtd3.bin"
        stock.write_bytes(bsr.write_squashfs(root, max_bytes=64 * 1024 * 1024))
        out = self.dir / "slim-root-extra.sqfs"
        with self.assertRaisesRegex(bsr.SlimRootError, "unsupported firmware layout"):
            bsr.build_slim_root(stock, BUSYBOX, APPLETS, OVERLAY, out,
                                busybox_pin_path=PIN)
        self.assertFalse(out.exists())

    def test_non_squashfs_backup_is_refused(self):
        stock = self.dir / "mtd3.bin"
        stock.write_bytes(b"this is not a hub backup" * 100)
        with self.assertRaisesRegex(bsr.SlimRootError, "not a SquashFS|corrupt|unsupported"):
            bsr.build_slim_root(stock, BUSYBOX, APPLETS, OVERLAY,
                                self.dir / "out.sqfs", busybox_pin_path=PIN)

    def test_missing_inputs_are_plain_errors(self):
        with self.assertRaisesRegex(bsr.SlimRootError, "not found"):
            bsr.build_slim_root(self.dir / "nope.bin", BUSYBOX, APPLETS, OVERLAY,
                                self.dir / "out.sqfs", busybox_pin_path=PIN)

    def test_oversize_is_refused_and_writes_nothing(self):
        root = stock_tree()
        stock = self.dir / "mtd3.bin"
        stock.write_bytes(bsr.write_squashfs(root, max_bytes=64 * 1024 * 1024))
        out = self.dir / "slim-root-extra.sqfs"
        with self.assertRaisesRegex(bsr.SlimRootError, "over the Layout R mtd3 limit"):
            bsr.build_slim_root(stock, BUSYBOX, APPLETS, OVERLAY, out,
                                busybox_pin_path=PIN, max_bytes=1024)
        self.assertFalse(out.exists())

    def test_busybox_pin_mismatch_is_refused(self):
        tampered = self.dir / "busybox"
        tampered.write_bytes(BUSYBOX.read_bytes() + b"x")
        stock = self.dir / "mtd3.bin"
        stock.write_bytes(bsr.write_squashfs(stock_tree(), max_bytes=64 * 1024 * 1024))
        with self.assertRaisesRegex(bsr.SlimRootError, "does not match build/pins/busybox"):
            bsr.build_slim_root(stock, tampered, APPLETS, OVERLAY,
                                self.dir / "out.sqfs", busybox_pin_path=PIN)

    def test_missing_pin_file_skips_the_pin_check(self):
        # The hub release zip carries no build/pins (release.py checked the
        # binary against the pin when the release was made).
        result = self.build(stock_tree(), busybox_pin_path=None)
        self.assertLessEqual(result["size"], bsr.MAX_BYTES)
        with tempfile.TemporaryDirectory() as tmp:
            stock = Path(tmp) / "mtd3.bin"
            stock.write_bytes(bsr.write_squashfs(stock_tree(), max_bytes=64 * 1024 * 1024))
            out = Path(tmp) / "out.sqfs"
            got = bsr.build_slim_root(stock, BUSYBOX, APPLETS, OVERLAY, out,
                                      busybox_pin_path=Path(tmp) / "no-pin")
            self.assertEqual(got["sha256"], result["sha256"])

    def test_elf_dt_needed_parser_and_check(self):
        self.assertEqual(bsr._elf_needed(fake_elf_with_needed("libfoo.so.1")),
                         ["libfoo.so.1"])
        self.assertIsNone(bsr._elf_needed(b"not an elf"))
        root = stock_tree()
        root.get("/usr/bin").children["hal"].data = fake_elf_with_needed("libfoo.so.1")
        with self.assertRaisesRegex(bsr.SlimRootError, "DT_NEEDED"):
            self.build(root)
        lib = bsr.Node("file", 0o755)
        root.get("/lib").children["libfoo.so.1"] = lib
        result = self.build(root)
        self.assertGreaterEqual(result["elf_checked"], 1)


def _backup_mtd3() -> Path | None:
    env = os.environ.get("HUB_MTD3_BACKUP")
    candidates = [Path(env)] if env else []
    candidates += [REPO.parent / "hub1-flash-backup-2026-12-07" / "mtd3.bin",
                   REPO.parent / "hub2-flash-backup-2026-12-05" / "mtd3.bin"]
    return next((p for p in candidates if p.is_file()), None)


@unittest.skipUnless(_backup_mtd3(), "no hub mtd3 backup beside the repo")
class RealBackupTest(unittest.TestCase):
    def test_real_backup_builds_within_the_cap(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / "slim-root-extra.sqfs"
            result = bsr.build_slim_root(_backup_mtd3(), BUSYBOX, APPLETS, OVERLAY,
                                         out, busybox_pin_path=PIN)
            self.assertEqual(result["input_inodes"], 652)
            self.assertEqual(result["files_after"], 283)
            self.assertEqual(result["dev_nodes"], 90)
            self.assertLessEqual(result["size"], 3_211_264)
            root = bsr.read_squashfs(out.read_bytes())
            stock = bsr.read_squashfs(_backup_mtd3().read_bytes())
            # Kept stock files are byte-identical to the owner's backup.
            for path in ("/usr/bin/hal", "/etc/init.d/rcS", "/opt/luaworks/luaworks"):
                self.assertEqual(root.get(path).data, stock.get(path).data, path)

    @unittest.skipUnless(os.environ.get("SLIM_ROOT_SH_OUTPUT"),
                         "SLIM_ROOT_SH_OUTPUT not set (build-slim-root.sh image)")
    def test_matches_build_slim_root_sh_tree(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / "slim-root-extra.sqfs"
            bsr.build_slim_root(_backup_mtd3(), BUSYBOX, APPLETS, OVERLAY, out,
                                busybox_pin_path=PIN)
            ours = bsr.tree_manifest(bsr.read_squashfs(out.read_bytes()))
            theirs = bsr.tree_manifest(bsr.read_squashfs(
                Path(os.environ["SLIM_ROOT_SH_OUTPUT"]).read_bytes()))
            self.assertEqual(set(ours), set(theirs))
            for path in ours:
                self.assertEqual(ours[path][0], theirs[path][0], path)  # kind
                if ours[path][0] in ("file", "symlink"):
                    self.assertEqual(ours[path][2], theirs[path][2], path)


@unittest.skipUnless(_backup_mtd3(), "no hub mtd3 backup beside the repo")
class InstallerSeamTest(unittest.TestCase):
    def test_installer_builds_slim_root_after_backup(self):
        sys.path.insert(0, str(REPO))
        import install_webui

        with tempfile.TemporaryDirectory() as tmp:
            backup = Path(tmp) / "backup"
            backup.mkdir()
            shutil.copyfile(_backup_mtd3(), backup / "mtd3.bin")
            result = install_webui.build_layout_r_slim_root(backup)
            out = Path(result["out"])
            self.assertTrue(out.is_file())
            self.assertEqual(out.parent.name, "layout-r-work")
            self.assertLessEqual(result["size"], 3_211_264)


if __name__ == "__main__":
    unittest.main()
