#!/usr/bin/env python3
"""Tests for build/kernel6-sprint1/tools/build_migrated_mtd4.py.

  python3 build/kernel6-sprint1/tests/test_build_migrated_mtd4.py

Covers design triage §5.2 items 1-9 offline using synthetic fixtures and,
when present beside the repo, read-only local flash backups (never printing
private file contents or modifying backup directories).
"""

from __future__ import annotations

import hashlib
import io
import json
import os
import shutil
import stat
import struct
import sys
import tarfile
import tempfile
import unittest
import zlib
from pathlib import Path
from unittest import mock

HERE = Path(__file__).resolve()
REPO = HERE.parents[3]
sys.path.insert(0, str(HERE.parents[1] / "tools"))
sys.path.insert(0, str(REPO / "tools" / "releases"))

import build_migrated_mtd4 as bmm  # noqa: E402
import release  # noqa: E402

DROPBEAR = REPO / "payload" / "bin" / "dropbearmulti"
DROPBEAR_PIN = REPO / "build" / "pins" / "dropbearmulti"

KNOWN_MTD0 = bytes([0xAA]) * 0x10000
KNOWN_MTD3 = bytes([0xBB]) * 0x400000

BACKUP_HUB1 = REPO.parent / "hub1-flash-backup-2026-12-07"
BACKUP_HUB2_STOCK = REPO.parent / "hub2-flash-backup-2026-12-05"
BACKUP_HUB2_K6S1E = REPO.parent / "hub2-flash-backup-2026-12-08-pre-hub1-import"


def _jcrc(data: bytes) -> int:
    return (zlib.crc32(data, 0xFFFFFFFF) ^ 0xFFFFFFFF) & 0xFFFFFFFF


def _sha256(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _md5(data: bytes) -> str:
    return hashlib.md5(data).hexdigest()


def _fake_uimage(name: str, payload_len: int = 1024, total_size: int = 0xF0000) -> bytes:
    payload = b"\x42" * payload_len
    hdr = struct.pack(
        ">7I4B32s",
        0x27051956, 0, 0, len(payload), 0x80002000, 0x80002100,
        zlib.crc32(payload) & 0xFFFFFFFF,
        5, 5, 2, 0, name.encode("ascii")[:31],
    )
    hdr = hdr[:4] + struct.pack(">I", zlib.crc32(hdr) & 0xFFFFFFFF) + hdr[8:]
    body = hdr + payload
    return body + b"\xff" * (total_size - len(body))


def _make_tar_from_tree(tree: bmm.Jffs2Tree, prefix: str = "data",
                        overrides: dict[str, bytes] | None = None) -> bytes:
    overrides = overrides or {}
    buf = io.BytesIO()
    with tarfile.open(fileobj=buf, mode="w", format=tarfile.USTAR_FORMAT) as tf:
        added_any = False
        base = f"{prefix}/"
        for rel, _ino, inode in tree.walk():
            if rel.startswith("upper/"):
                norm = rel[len("upper/"):]
            else:
                norm = rel
            if not norm.startswith(base):
                continue
            sub = "./" + norm[len(base):]
            ti = tarfile.TarInfo(name=sub)
            ti.uid = inode.uid
            ti.gid = inode.gid
            ti.mode = stat.S_IMODE(inode.mode)
            ti.mtime = inode.mtime
            if stat.S_ISDIR(inode.mode):
                ti.type = tarfile.DIRTYPE
                tf.addfile(ti)
                added_any = True
            elif stat.S_ISREG(inode.mode):
                raw = overrides.get(norm, inode.data)
                ti.type = tarfile.REGTYPE
                ti.size = len(raw)
                tf.addfile(ti, io.BytesIO(raw))
                added_any = True
            elif stat.S_ISLNK(inode.mode):
                ti.type = tarfile.SYMTYPE
                ti.linkname = inode.data.decode("utf-8", "surrogateescape")
                tf.addfile(ti)
                added_any = True
        if not added_any:
            ti = tarfile.TarInfo(name="./.keep")
            ti.type = tarfile.REGTYPE
            ti.size = 0
            tf.addfile(ti, io.BytesIO(b""))
    return buf.getvalue()


def _write_step0_backup(
    backup_dir: Path,
    mtd4_bytes: bytes,
    *,
    starting_state: str = "stock-2.6.31",
    osrelease: str = "2.6.31-g89d565c",
    data_tar_bytes: bytes | None = None,
    real_dir: Path | None = None,
    capture_verified: bool = True,
    include_atomic: bool = True,
    remote_alg: str = "sha256",
    tamper_mtd4_after: bool = False,
    swap_manifest_only: bool = False,
    known_mtd0_sha: str | None = None,
    known_mtd3_sha: str | None = None,
) -> Path:
    backup_dir.mkdir(parents=True, exist_ok=True)
    sizes = [0x10000, 0xF0000, 0xF0000, 0x400000, 0x500000, 0x500000, 0x10000]
    names = ["u-boot", "kernel", "kernel2", "root", "data", "cache", "mfg"]
    offsets = [0, 0x10000, 0x100000, 0x1F0000, 0x5F0000, 0xAF0000, 0xFF0000]

    part_bytes: list[bytes] = []
    for i, sz in enumerate(sizes):
        if i == 4:
            part_bytes.append(mtd4_bytes)
        elif real_dir is not None and (real_dir / f"mtd{i}.bin").is_file():
            part_bytes.append((real_dir / f"mtd{i}.bin").read_bytes())
        elif i in (1, 2):
            part_bytes.append(_fake_uimage("Harmony-Stock", total_size=sz))
        elif i == 5:
            part_bytes.append(b"\xff" * sz)
        else:
            part_bytes.append(bytes([0x10 + i]) * sz)

    if data_tar_bytes is None:
        tree = bmm.parse_jffs2(mtd4_bytes)
        data_tar_bytes = _make_tar_from_tree(tree)

    sha_lines = []
    md5_lines = []
    partitions = []
    for i, raw in enumerate(part_bytes):
        fn = f"mtd{i}.bin"
        (backup_dir / fn).write_bytes(raw)
        sha = _sha256(raw)
        md5 = _md5(raw)
        rval = sha if remote_alg == "sha256" else md5
        dev_path = f"/dev/mtd{i}ro"
        (backup_dir / f"mtd{i}.remote-{remote_alg}.txt").write_text(f"{rval}  {dev_path}\n")
        sha_lines.append(f"{sha}  {fn}\n")
        md5_lines.append(f"{md5}  {fn}\n")
        rec = {
            "index": i,
            "dev": f"mtd{i}",
            "name": names[i],
            "file": fn,
            "offset": offsets[i],
            "expectedBytes": sizes[i],
            "actualBytes": len(raw),
            "deviceRead": dev_path,
            "localSha256": sha,
            "localMd5": md5,
            "remoteAlgorithm": remote_alg,
            "remoteBefore": rval,
            "remoteAfter": rval,
            "changedDuringCapture": False,
            "verified": True,
            "reason": None,
        }
        if i == 4:
            rec["remoteAfterData"] = ("0" * len(rval)) if tamper_mtd4_after else rval
        partitions.append(rec)

    (backup_dir / "data-backup.tar").write_bytes(data_tar_bytes)
    tsha = _sha256(data_tar_bytes)
    tmd5 = _md5(data_tar_bytes)
    trval = tsha if remote_alg == "sha256" else tmd5
    (backup_dir / f"data-backup.remote-{remote_alg}.txt").write_text(f"{trval}  -\n")
    sha_lines.append(f"{tsha}  data-backup.tar\n")
    md5_lines.append(f"{tmd5}  data-backup.tar\n")

    (backup_dir / "SHA256SUMS.txt").write_text("".join(sha_lines))
    (backup_dir / "MD5_LOCAL.txt").write_text("".join(md5_lines))

    m0_sha = _sha256(part_bytes[0])
    m3_sha = _sha256(part_bytes[3])
    m0_status = "known" if (known_mtd0_sha and m0_sha == known_mtd0_sha) or m0_sha in bmm.KNOWN_MTD0_SHA256 else "unsupported"
    m3_status = "known-4.15.600" if (known_mtd3_sha and m3_sha == known_mtd3_sha) or m3_sha in bmm.KNOWN_MTD3_SHA256 else "unsupported"

    manifest = {
        "schemaVersion": 1,
        "createdAt": "2026-12-21T00:00:00.000Z",
        "folderName": backup_dir.name,
        "limitations": [],
        "preflight": {
            "kernel": {"osrelease": osrelease},
            "partitions": {"matchesStock": True},
        },
        "startingState": starting_state,
        "captureVerified": capture_verified,
        "partitions": partitions,
        "dataBackup": {
            "file": "data-backup.tar",
            "sourcePath": "/data",
            "bytes": len(data_tar_bytes),
            "localSha256": tsha,
            "localMd5": tmd5,
            "remoteAlgorithm": remote_alg,
            "remoteHash": trval,
            "remoteTarExit": 0,
            "changedDuringCapture": False,
            "archiveValid": True,
            "verified": True,
            "reason": None,
        },
        "knownHashes": {
            "mtd0": {"status": m0_status, "actual": m0_sha},
            "mtd3": {"status": m3_status, "actual": m3_sha},
        },
        "stockRestoreSuitability": {
            "suitable": starting_state == "stock-2.6.31" and m0_status == "known" and m3_status == "known-4.15.600",
            "status": "stock-restore-candidate" if starting_state == "stock-2.6.31" else "not-stock-restore-set",
        },
    }
    if include_atomic:
        manifest["atomicSnapshot"] = False
    if swap_manifest_only:
        manifest["partitions"][4]["localSha256"] = "f" * 64
    (backup_dir / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    return backup_dir


def _add_file(tree: bmm.Jffs2Tree, path: str, data: bytes, mode: int = 0o644,
              uid: int = 0, gid: int = 0) -> int:
    parent_path, name = os.path.split(path)
    pino = tree.ensure_dir(parent_path)
    ino = tree.add_inode(stat.S_IFREG | mode, uid=uid, gid=gid, data=data)
    tree.link(pino, name.encode("utf-8"), ino)
    return ino


def _add_symlink(tree: bmm.Jffs2Tree, path: str, target: str) -> int:
    parent_path, name = os.path.split(path)
    pino = tree.ensure_dir(parent_path)
    ino = tree.add_inode(stat.S_IFLNK | 0o777, data=target.encode("utf-8"))
    tree.link(pino, name.encode("utf-8"), ino)
    return ino


def _add_special(tree: bmm.Jffs2Tree, path: str, kind_mode: int,
                 rdev: tuple[int, int] = (0, 0)) -> int:
    parent_path, name = os.path.split(path)
    pino = tree.ensure_dir(parent_path)
    ino = tree.add_inode(kind_mode, rdev=rdev)
    tree.link(pino, name.encode("utf-8"), ino)
    return ino


def _build_synthetic_stock_tree() -> bmm.Jffs2Tree:
    t = bmm.Jffs2Tree()
    # Category (d) live data, creds, special nodes, permissions
    _add_file(t, "home/root/.ssh/authorized_keys", b"ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAItest user@test\n", 0o600)
    t.inodes[t.get("home/root/.ssh")[0]].mode = stat.S_IFDIR | 0o700
    _add_file(t, "etc/dropbear/dropbear_ed25519_host_key", b"fake-host-key-bytes", 0o600)
    _add_file(t, "etc/wpa_supplicant.conf", b'network={\n ssid="test"\n}\n', 0o600)
    _add_file(t, "etc/passwd", b"root:x:0:0:root:/home/root:/bin/sh\n", 0o644)
    _add_file(t, "data/resources/DeviceList.json", json.dumps({"devices": ["melodious-webos-1"]}).encode(), 0o644)
    _add_file(t, "data/resources/Settings.json", b'{"tz":"UTC"}\n', 0o644)
    _add_file(t, "data/resources/custom-photo.png", b"\x89PNG\r\n\x1a\nfake", 0o644)
    _add_file(t, "data/codex/bin/hal_remotes", b"hal-remotes-bin", 0o755)
    _add_file(t, "data/codex/two_screen.conf", b"1\n", 0o644)
    _add_file(t, "data/codex/usb_eth.conf", b"ENABLED=1\n", 0o644)
    _add_file(t, "data/codex/hub_id", b"12345678\n", 0o644)
    _add_file(t, "data/codex/webos/tvs.tsv", b"192.0.2.10\tkey\n", 0o600)
    _add_file(t, "data/codex/androidtv/client.crt.der", b"cert-bytes", 0o600)
    _add_file(t, "data/codex/androidtv/client.key.der", b"key-bytes", 0o600)
    _add_file(t, "pkg/heos/manifest.json", b'{"id":"heos"}', 0o644)
    _add_file(t, "pkg/nest/manifest.json", b'{"id":"nest"}', 0o644)
    _add_file(t, "pkg/caseta/manifest.json", b'{"id":"caseta"}', 0o644)
    _add_file(t, "pkg/smartthings/manifest.json", b'{"id":"st"}', 0o644)
    _add_file(t, "pkg/qivicon/manifest.json", b'{"id":"qiv"}', 0o644)
    _add_file(t, "pkg/rootcertificates/cacert.pem", b"ca-bytes", 0o644)
    _add_file(t, "var/lib/bluetooth/00:11:22:33:44:55/linkkeys", b"lk", 0o600)
    _add_file(t, "var/lib/dbus/machine-id", b"0123456789abcdef\n", 0o644)
    _add_file(t, "data/codexmqtt/config.json", b'{"host":"127.0.0.1"}\n', 0o600)
    _add_special(t, "dev/log", stat.S_IFSOCK | 0o666)
    _add_special(t, "etc/bluetooth/pin_exchange_fifo", stat.S_IFIFO | 0o644)
    # Kept hardlink pair inside Category (d)
    h1_ino = _add_file(t, "data/codex/keep-link-a", b"shared-content", 0o640, uid=10, gid=20)
    t.link(t.ensure_dir("data/codex"), b"keep-link-b", h1_ino)

    # Category (e) stale 2.x payload
    _add_file(t, "data/codex/bin/codex_webui", b"old-2x-webui", 0o755)
    _add_file(t, "data/codex/bin/dropbearmulti", b"old-2x-dropbear", 0o755)
    _add_symlink(t, "data/codex/bin/dropbear", "dropbearmulti")
    _add_symlink(t, "data/codex/bin/dropbearkey", "dropbearmulti")
    _add_file(t, "etc/init.d/rcS.local", b"old-rcS", 0o755)
    _add_file(t, "pkg/haautomation/haautomation.lua", b"old-ha", 0o644)

    # Category (a) 2.x-only leftovers
    _add_file(t, "data/codex/bin/busybox-extra", b"bb" * 1000, 0o755)
    _add_file(t, "data/codex/bin/k6-insmod", b"k6i", 0o755)
    _add_file(t, "data/codex/bin/k6-loop", b"k6l", 0o755)
    _add_file(t, "data/codex/bin/MANIFEST.txt", b"old manifest", 0o644)
    _add_file(t, "data/codex/update_state.conf", b"v=2", 0o644)
    _add_file(t, "data/codex/modules/usb-net/r8152.ko", b"ko", 0o644)
    _add_file(t, "data/codexssh_1234_stage/file.bin", b"stage", 0o644)
    _add_file(t, "data/codexssh_1234_keycheck.txt", b"kc", 0o644)
    _add_file(t, "pkg/codexssh_abcd/manifest.json", b"{}", 0o644)
    _add_file(t, "data/rootssh/bin/dropbearmulti", b"rootssh-db", 0o755)
    _add_file(t, "cache/old-log.txt", b"cache-junk", 0o644)
    _add_file(t, "data/codex/plugins/bundled/old.stamp", b"1", 0o644)
    # Legacy TV daemons (both needed and uninstalled here)
    _add_file(t, "data/codex/bin/codex_webos", b"legacy-webos-bin", 0o755)
    _add_file(t, "data/codex/webos_service.sh", b"#!/bin/sh\n", 0o755)
    _add_file(t, "data/codex/bin/codex_androidtv", b"legacy-atv-bin", 0o755)
    _add_file(t, "data/codex/androidtv_service.sh", b"#!/bin/sh\n", 0o755)
    # Unionfs whiteouts
    _add_file(t, "etc/.wh.__dir_opaque", b"", 0o644)
    _add_file(t, "data/codex/modules/.wh.__dir_opaque", b"", 0o644)
    _add_file(t, "etc/.wh.removed_file", b"", 0o644)

    # Category (b) backups & handoffs
    _add_file(t, "data/codex/resource-backups/20261201_000000/DeviceList.json", b"{}", 0o644)
    _add_file(t, "data/codex/resource-backups/20261204_232903/DeviceList.json", b"{}", 0o644)
    _add_file(t, "data/codex/resource-backups/settings_19700101_000001/config.json", b"{}", 0o600)
    _add_file(t, "data/codex/resource-backups/settings_20261208_010724/config.json", b"{}", 0o600)
    _add_file(t, "data/codex-backups/webui-handoff-20261119-151319/f", b"old", 0o644)
    _add_file(t, "data/codex-backups/webui-handoff-20261123-150938/f", b"new", 0o644)
    _add_file(t, "data/codex-backups/.incomplete-webui-handoff-20261201/f", b"inc", 0o644)
    _add_file(t, "data/codex-backups/one-off-diag/x", b"diag", 0o644)
    _add_file(t, "etc/passwd.bak.776", b"oldpw", 0o644)

    # Category (c) logs
    _add_file(t, "data/codex/ir-events.log", b"ir0\n", 0o644)
    _add_file(t, "data/codex/ir-events.log.1", b"ir1\n", 0o644)
    _add_file(t, "etc/usagelog", b"usage-bytes\n" * 50, 0o644)
    big_lines = [f"line-{i:05d}-{'x' * 90}\n".encode() for i in range(600)]
    _add_file(t, "data/codex/last-boot.log", b"".join(big_lines), 0o644)
    return t


def _pack_to_5m(tree: bmm.Jffs2Tree) -> bytes:
    raw, _ = bmm.write_jffs2(tree, max_bytes=0x500000)
    return raw + b"\xff" * (0x500000 - len(raw))


class MigratedMtd4BuilderTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = Path(self.tmp.name)

    def tearDown(self):
        self.tmp.cleanup()

    def _run_build(self, backup_dir: Path, out_path: Path | None = None, **kw) -> tuple[dict, bmm.Jffs2Tree]:
        out = out_path or (self.dir / "out" / "mtd4-layout-r.jffs2")
        kw.setdefault("dropbear_pin_path", DROPBEAR_PIN)
        kw.setdefault("allow_unknown_stock_hashes", True)
        res = bmm.build_migrated_mtd4(backup_dir, REPO, DROPBEAR, out, **kw)
        tree = bmm.parse_jffs2(out.read_bytes())
        return res, tree

    def test_1_2_3_4_synthetic_stock_migration(self):
        src = _build_synthetic_stock_tree()
        backup = _write_step0_backup(self.dir / "bkp", _pack_to_5m(src))
        out = self.dir / "out" / "mtd4-layout-r.jffs2"
        res, tree = self._run_build(backup, out)

        # Output constraints & sidecars
        data = out.read_bytes()
        self.assertEqual(len(data) % 65536, 0)
        self.assertLessEqual(len(data), bmm.LAYOUT_R_MTD4_BYTES)
        self.assertEqual(Path(f"{out}.sha256").read_text().strip(), _sha256(data))
        report = json.loads(Path(f"{out}.report.json").read_text())
        self.assertEqual(report["floorKiB"], 1536)
        self.assertNotIn("AAAAC3NzaC1lZDI1NTE5", json.dumps(report))
        self.assertNotIn("fake-host-key-bytes", json.dumps(report))

        # Root layout: only /upper and empty /work
        root_children = sorted(k.decode() for k in tree.children[1])
        self.assertEqual(root_children, ["upper", "work"])
        self.assertEqual(stat.S_IMODE(tree.get("upper")[1].mode), 0o755)
        self.assertEqual(stat.S_IMODE(tree.get("work")[1].mode), 0o700)
        self.assertEqual(tree.children[tree.get("work")[0]], {})

        # Category (d) preserved byte-for-byte with modes/uid/gid/special/hardlink
        self.assertEqual(tree.get("upper/home/root/.ssh/authorized_keys")[1].data,
                         b"ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAItest user@test\n")
        self.assertEqual(stat.S_IMODE(tree.get("upper/home/root/.ssh")[1].mode), 0o700)
        self.assertEqual(stat.S_IMODE(tree.get("upper/home/root/.ssh/authorized_keys")[1].mode), 0o600)
        self.assertEqual(tree.get("upper/data/codex/bin/hal_remotes")[1].data, b"hal-remotes-bin")
        self.assertEqual(tree.get("upper/data/codex/two_screen.conf")[1].data, b"1\n")
        self.assertEqual(tree.get("upper/data/codex/usb_eth.conf")[1].data, b"ENABLED=1\n")
        self.assertEqual(tree.get("upper/data/resources/custom-photo.png")[1].data, b"\x89PNG\r\n\x1a\nfake")
        for pkg in ("heos", "nest", "caseta", "smartthings", "qivicon", "rootcertificates"):
            self.assertIsNotNone(tree.get(f"upper/pkg/{pkg}"), pkg)
        self.assertEqual(tree.get("upper/data/codex/webos/tvs.tsv")[1].data, b"192.0.2.10\tkey\n")
        self.assertEqual(tree.get("upper/data/codex/androidtv/client.key.der")[1].data, b"key-bytes")
        sock = tree.get("upper/dev/log")[1]
        self.assertTrue(stat.S_ISSOCK(sock.mode))
        self.assertEqual(stat.S_IMODE(sock.mode), 0o666)
        fifo = tree.get("upper/etc/bluetooth/pin_exchange_fifo")[1]
        self.assertTrue(stat.S_ISFIFO(fifo.mode))
        self.assertEqual(stat.S_IMODE(fifo.mode), 0o644)
        la = tree.get("upper/data/codex/keep-link-a")
        lb = tree.get("upper/data/codex/keep-link-b")
        self.assertEqual(la[0], lb[0])
        self.assertEqual((la[1].uid, la[1].gid, stat.S_IMODE(la[1].mode)), (10, 20, 0o640))

        # Category (a) dropped + whiteouts translated
        for dropped in (
            "upper/data/codex/bin/busybox-extra",
            "upper/data/codex/bin/k6-insmod",
            "upper/data/codex/bin/k6-loop",
            "upper/data/codex/bin/MANIFEST.txt",
            "upper/data/codex/update_state.conf",
            "upper/data/codex/modules",
            "upper/data/codexssh_1234_stage",
            "upper/data/codexssh_1234_keycheck.txt",
            "upper/pkg/codexssh_abcd",
            "upper/data/rootssh",
            "upper/cache",
            "upper/data/codex/plugins/bundled",
            "upper/etc/.wh.__dir_opaque",
            "upper/etc/.wh.removed_file",
            "upper/data/codex/ir-events.log",
            "upper/data/codex/ir-events.log.1",
            "upper/data/codex/resource-backups/20261201_000000",
            "upper/data/codex/resource-backups/settings_19700101_000001",
            "upper/data/codex-backups/webui-handoff-20261119-151319",
            "upper/data/codex-backups/.incomplete-webui-handoff-20261201",
            "upper/data/codex-backups/one-off-diag",
            "upper/etc/passwd.bak.776",
        ):
            self.assertIsNone(tree.get(dropped), dropped)
        self.assertEqual(tree.get("upper/etc")[1].xattrs.get((5, b"overlay.opaque")), b"y")
        wh_node = tree.get("upper/etc/removed_file")[1]
        self.assertTrue(stat.S_ISCHR(wh_node.mode))
        self.assertEqual(wh_node.rdev, (0, 0))
        self.assertEqual(stat.S_IMODE(wh_node.mode), 0)

        # Category (b) newest kept (including newest handoff and settings backup)
        self.assertIsNotNone(tree.get("upper/data/codex/resource-backups/20261204_232903/DeviceList.json"))
        self.assertIsNotNone(tree.get("upper/data/codex/resource-backups/settings_20261208_010724/config.json"))
        self.assertEqual(tree.get("upper/data/codex-backups/webui-handoff-20261123-150938/f")[1].data, b"new")
        self.assertEqual(report["keptNewest"]["resourceBackup"], "20261204_232903")
        self.assertEqual(report["keptNewest"]["settingsBackup"], "settings_20261208_010724")
        self.assertEqual(report["keptNewest"]["handoff"], "webui-handoff-20261123-150938")

        # Category (c) logs truncated/capped
        ul = tree.get("upper/etc/usagelog")[1]
        self.assertEqual(ul.data, b"")
        self.assertEqual(stat.S_IMODE(ul.mode), 0o644)
        lb_log = tree.get("upper/data/codex/last-boot.log")[1].data
        self.assertLessEqual(len(lb_log), 32768)
        self.assertTrue(lb_log.endswith(b"".join([f"line-{i:05d}-{'x' * 90}\n".encode() for i in range(595, 600)])))
        self.assertTrue(lb_log.startswith(b"line-"))

        # Category (e) 3.0 payload installed once, usb-net excluded, migration record written
        self.assertEqual(tree.get("upper/data/codex/bin/codex_webui")[1].data,
                         (REPO / "payload/bin/codex_webui").read_bytes())
        self.assertEqual(tree.get("upper/data/codex/bin/dropbearmulti")[1].data, DROPBEAR.read_bytes())
        self.assertEqual(tree.get("upper/data/codex/bin/dropbear")[1].data, b"dropbearmulti")
        self.assertTrue(stat.S_ISLNK(tree.get("upper/data/codex/bin/dropbear")[1].mode))
        self.assertEqual(tree.get("upper/data/codex/bin/dropbearkey")[1].data, b"dropbearmulti")
        self.assertEqual(tree.get("upper/pkg/haautomation/haautomation.lua")[1].data,
                         (REPO / "payload/haautomation/haautomation.lua").read_bytes())
        self.assertIsNotNone(tree.get("upper/data/codex/repair_remote_maps"))
        for rel, (dest, mode, _tier) in release.HUB_FILES.items():
            if rel.startswith("payload/modules/usb-net/"):
                self.assertIsNone(tree.get("upper/" + dest.lstrip("/")), rel)
            else:
                got = tree.get("upper/" + dest.lstrip("/"))
                self.assertIsNotNone(got, rel)
                self.assertEqual(stat.S_IMODE(got[1].mode), int(mode, 8), rel)
                self.assertEqual(got[1].data, (REPO / rel).read_bytes(), rel)

        mig_rec = json.loads(tree.get("upper/" + bmm.MIGRATION_RECORD_PATH)[1].data.decode())
        self.assertEqual(mig_rec["schemaVersion"], 1)
        self.assertEqual(mig_rec["legacyTvKept"], {"webos": True, "androidtv": True})
        self.assertEqual(res["legacyTvKept"], {"webos": True, "androidtv": True})
        self.assertIsNotNone(tree.get("upper/data/codex/bin/codex_webos"))
        self.assertIsNotNone(tree.get("upper/data/codex/bin/codex_androidtv"))

    def test_4_payload_refuses_mpk_and_bad_dropbear_pin(self):
        src = _build_synthetic_stock_tree()
        backup = _write_step0_backup(self.dir / "bkp", _pack_to_5m(src))
        bad_db = self.dir / "dropbearmulti"
        bad_db.write_bytes(DROPBEAR.read_bytes() + b"tamper")
        out = self.dir / "out.jffs2"
        with self.assertRaisesRegex(bmm.MigratedMtd4Error, "dropbearmulti"):
            bmm.build_migrated_mtd4(backup, REPO, bad_db, out,
                                    dropbear_pin_path=DROPBEAR_PIN,
                                    allow_unknown_stock_hashes=True)
        self.assertFalse(out.exists())

        # Fake payload dir containing a bundled .mpk
        fake_payload = self.dir / "payload-root"
        shutil.copytree(REPO / "payload", fake_payload / "payload")
        shutil.copytree(REPO / "tools" / "releases", fake_payload / "tools" / "releases")
        (fake_payload / "payload" / "plugins" / "evil.mpk").write_bytes(b"MPK1")
        with self.assertRaisesRegex(bmm.MigratedMtd4Error, r"\.mpk|bundled"):
            bmm.build_migrated_mtd4(backup, fake_payload, DROPBEAR, out,
                                    dropbear_pin_path=DROPBEAR_PIN,
                                    allow_unknown_stock_hashes=True)
        self.assertFalse(out.exists())

    def test_5_legacy_tv_needed_and_installed_matrix(self):
        cases = [
            ("webos_tsv", {"data/codex/webos/tvs.tsv": b"t\n"}, False, True, False),
            ("atv_cert", {"data/codex/androidtv/client.crt.der": b"c"}, False, False, True),
            ("devicelist_webos", {"data/resources/DeviceList.json": b'{"d":"melodious-webos-9"}'}, False, True, False),
            ("devicelist_atv", {"data/resources/DeviceList.json": b'{"d":"melodious-androidtv-9"}'}, False, False, True),
            ("state_webos", {"data/codex/plugins/state/com.melodious.webos/cfg": b"x"}, False, True, False),
            ("vault_atv", {"data/codex/plugins/state/com.melodious.androidtv/vault/k": b"k"}, False, False, True),
            ("none_needed", {"data/resources/DeviceList.json": b'{"d":"ir"}'}, False, False, False),
            ("both_installed", {
                "data/codex/webos/tvs.tsv": b"t\n",
                "data/codex/androidtv/client.crt.der": b"c",
            }, True, False, False),
        ]
        for label, extra, installed, want_webos, want_atv in cases:
            with self.subTest(case=label):
                t = bmm.Jffs2Tree()
                _add_file(t, "data/codex/bin/codex_webos", b"w", 0o755)
                _add_file(t, "data/codex/webos_service.sh", b"ws", 0o755)
                _add_file(t, "data/codex/bin/codex_androidtv", b"a", 0o755)
                _add_file(t, "data/codex/androidtv_service.sh", b"as", 0o755)
                for p, content in extra.items():
                    _add_file(t, p, content, 0o600)
                if installed:
                    _add_file(t, "data/codex/plugins/registry/0", b"com.melodious.webos 1 0\n", 0o600)
                    _add_file(t, "data/codex/plugins/slots/com.melodious.webos/1/manifest.json", b"{}", 0o644)
                    _add_file(t, "data/codex/plugins/registry/1", b"com.melodious.androidtv 2 0\n", 0o600)
                    _add_file(t, "data/codex/plugins/slots/com.melodious.androidtv/2/manifest.json", b"{}", 0o644)
                bkp = _write_step0_backup(self.dir / f"b-{label}", _pack_to_5m(t))
                out = self.dir / f"o-{label}.jffs2"
                res, built = self._run_build(bkp, out)
                self.assertEqual(res["legacyTvKept"], {"webos": want_webos, "androidtv": want_atv})
                self.assertEqual(built.get("upper/data/codex/bin/codex_webos") is not None, want_webos)
                self.assertEqual(built.get("upper/data/codex/webos_service.sh") is not None, want_webos)
                self.assertEqual(built.get("upper/data/codex/bin/codex_androidtv") is not None, want_atv)
                self.assertEqual(built.get("upper/data/codex/androidtv_service.sh") is not None, want_atv)
                # Credential stores always kept
                for p in extra:
                    if "/webos/" in p or "/androidtv/" in p or "/plugins/" in p:
                        self.assertIsNotNone(built.get("upper/" + p), p)

    def test_6_refusals_leave_zero_output(self):
        src = _build_synthetic_stock_tree()
        raw_5m = _pack_to_5m(src)

        def assert_refused(name: str, backup: Path, out: Path | None = None, **kw):
            target = out or (self.dir / f"ref-{name}.jffs2")
            kw.setdefault("dropbear_pin_path", DROPBEAR_PIN)
            with self.assertRaises(bmm.MigratedMtd4Error, msg=name):
                bmm.build_migrated_mtd4(backup, REPO, DROPBEAR, target, **kw)
            self.assertFalse(target.exists(), name)

        # Tampered mtd4.bin hash
        b = _write_step0_backup(self.dir / "tamper", raw_5m)
        m4 = bytearray((b / "mtd4.bin").read_bytes())
        m4[200] ^= 0xFF
        (b / "mtd4.bin").write_bytes(bytes(m4))
        assert_refused("tampered_mtd4", b, allow_unknown_stock_hashes=True)

        # Bad JFFS2 hdr_crc (hashes updated so CRC check itself catches it)
        src_tar = _make_tar_from_tree(src)
        bad_crc = bytearray(raw_5m)
        bad_crc[20] ^= 0x01
        b = _write_step0_backup(self.dir / "badcrc", bytes(bad_crc), data_tar_bytes=src_tar)
        assert_refused("bad_crc", b, allow_unknown_stock_hashes=True)

        # Truncated/garbage mtd4
        b = _write_step0_backup(self.dir / "garbage", b"NOTJFFS2" * (0x500000 // 8), data_tar_bytes=src_tar)
        assert_refused("garbage", b, allow_unknown_stock_hashes=True)

        # Mismatched data-backup.tar
        bad_tar = _make_tar_from_tree(src, overrides={"data/resources/Settings.json": b'{"tz":"PST"}\n'})
        b = _write_step0_backup(self.dir / "tarmis", raw_5m, data_tar_bytes=bad_tar)
        assert_refused("tar_mismatch", b, allow_unknown_stock_hashes=True)

        # Manifest from A with mtd4 from B
        b = _write_step0_backup(self.dir / "swapm", raw_5m, swap_manifest_only=True)
        assert_refused("manifest_mismatch", b, allow_unknown_stock_hashes=True)

        # captureVerified false
        b = _write_step0_backup(self.dir / "unver", raw_5m, capture_verified=False)
        assert_refused("capture_unverified", b, allow_unknown_stock_hashes=True)

        # atomicSnapshot missing
        b = _write_step0_backup(self.dir / "noatom", raw_5m, include_atomic=False)
        assert_refused("missing_atomic", b, allow_unknown_stock_hashes=True)

        # remoteAfterData mismatch
        b = _write_step0_backup(self.dir / "afterdata", raw_5m, tamper_mtd4_after=True)
        assert_refused("after_data_mismatch", b, allow_unknown_stock_hashes=True)

        # indeterminate startingState
        b = _write_step0_backup(self.dir / "indet", raw_5m, starting_state="indeterminate")
        assert_refused("indeterminate", b, allow_unknown_stock_hashes=True)

        # Unknown mtd0/mtd3 SHA-256 (default strict check)
        b = _write_step0_backup(self.dir / "unkhash", raw_5m)
        assert_refused("unknown_stock_hashes", b, allow_unknown_stock_hashes=False)

        # Corrupt DeviceList.json
        corrupt_json_t = _build_synthetic_stock_tree()
        _add_file(corrupt_json_t, "data/resources/DeviceList.json", b"{broken json", 0o644)
        b = _write_step0_backup(self.dir / "badjson", _pack_to_5m(corrupt_json_t))
        assert_refused("bad_json", b, allow_unknown_stock_hashes=True)

        # Conflicting .wh.<name> with live sibling
        conf_t = _build_synthetic_stock_tree()
        _add_file(conf_t, "etc/passwd", b"root:x:0:0:::\n", 0o644)
        _add_file(conf_t, "etc/.wh.passwd", b"", 0o644)
        b = _write_step0_backup(self.dir / "whconf", _pack_to_5m(conf_t))
        assert_refused("wh_conflict", b, allow_unknown_stock_hashes=True)

        # Symlink inside backupDir
        b = _write_step0_backup(self.dir / "symlinkbkp", raw_5m)
        (b / "sneaky").symlink_to(self.dir)
        assert_refused("symlink_in_backup", b, allow_unknown_stock_hashes=True)

        # Output inside backupDir
        b = _write_step0_backup(self.dir / "outinside", raw_5m)
        assert_refused("out_inside_backup", b, out=b / "mtd4-layout-r.jffs2",
                       allow_unknown_stock_hashes=True)

        # Mixed flat + upper/ root
        mix_t = bmm.Jffs2Tree()
        _add_file(mix_t, "upper/etc/a", b"1", 0o644)
        _add_file(mix_t, "etc/b", b"2", 0o644)
        b = _write_step0_backup(self.dir / "mixed", _pack_to_5m(mix_t),
                                starting_state="two-slot-6.18", osrelease="6.18.65")
        assert_refused("mixed_root", b, allow_unknown_stock_hashes=True)

    def test_7_two_slot_overlay_xattrs_whiteouts_and_hardlinks(self):
        t = bmm.Jffs2Tree()
        etc_ino = t.ensure_dir("upper/etc")
        t.inodes[etc_ino].xattrs[(5, b"overlay.opaque")] = b"y"
        t.inodes[etc_ino].xattrs[(5, b"overlay.origin")] = b"\x00\x01\x02\x03"
        _add_file(t, "upper/etc/keep.conf", b"ok\n", 0o644)
        _add_file(t, "upper/etc/.wh.hidden", b"", 0o644)
        sub_ino = t.ensure_dir("upper/etc/sub")
        t.inodes[sub_ino].xattrs[(5, b"overlay.origin")] = b"stale"
        _add_file(t, "upper/etc/sub/.wh.__dir_opaque", b"", 0o644)
        # Hardlink pair across dropped rootssh + kept codex/bin (overwritten by payload)
        db_ino = _add_file(t, "upper/data/codex/bin/dropbearmulti", b"old-db", 0o755)
        t.link(t.ensure_dir("upper/data/rootssh/bin"), b"dropbearmulti", db_ino)
        # Kept hardlink pair
        shared_ino = _add_file(t, "upper/data/shared/one", b"same", 0o600)
        t.link(t.ensure_dir("upper/data/shared"), b"two", shared_ino)
        # Leaked cache + work
        _add_file(t, "upper/cache/junk.log", b"leak", 0o644)
        _add_file(t, "work/work/stale", b"w", 0o644)
        _add_file(t, "upper/home/root/.ssh/authorized_keys", b"ssh-ed25519 AAAA test\n", 0o600)

        b = _write_step0_backup(self.dir / "twoslot", _pack_to_5m(t),
                                starting_state="two-slot-6.18", osrelease="6.18.65")
        out = self.dir / "twoslot.jffs2"
        _res, built = self._run_build(b, out)

        self.assertEqual(sorted(k.decode() for k in built.children[1]), ["upper", "work"])
        self.assertEqual(built.children[built.get("work")[0]], {})
        self.assertIsNone(built.get("upper/cache"))
        self.assertIsNone(built.get("upper/data/rootssh"))
        self.assertIsNone(built.get("upper/etc/.wh.hidden"))
        self.assertIsNone(built.get("upper/etc/sub/.wh.__dir_opaque"))
        etc_x = built.get("upper/etc")[1].xattrs
        self.assertEqual(etc_x.get((5, b"overlay.opaque")), b"y")
        self.assertNotIn((5, b"overlay.origin"), etc_x)
        sub_x = built.get("upper/etc/sub")[1].xattrs
        self.assertEqual(sub_x.get((5, b"overlay.opaque")), b"y")
        self.assertNotIn((5, b"overlay.origin"), sub_x)
        wh = built.get("upper/etc/hidden")[1]
        self.assertTrue(stat.S_ISCHR(wh.mode))
        self.assertEqual(wh.rdev, (0, 0))
        self.assertEqual(built.get("upper/data/shared/one")[0], built.get("upper/data/shared/two")[0])
        self.assertEqual(built.get("upper/data/codex/bin/dropbearmulti")[1].data, DROPBEAR.read_bytes())

    def _build_from(self, name: str, files: dict[str, bytes],
                    preferences: bytes | None = None) -> tuple[dict, bmm.Jffs2Tree]:
        t = bmm.Jffs2Tree()
        _add_file(t, "home/root/.ssh/authorized_keys", b"ssh-ed25519 AAAA test\n", 0o600)
        for path, data in files.items():
            _add_file(t, path, data, 0o640)  # a mode the builder never uses itself
        if preferences is not None:
            _add_file(t, "data/luaworks/provision/preferences", preferences)
        return self._run_build(_write_step0_backup(self.dir / name, _pack_to_5m(t)), self.dir / f"{name}.jffs2")

    def test_first_install_files_match_the_installers_own_list(self):
        """A hub that never ran 2.x gets every file install_webui.py writes on a first install, and no others."""
        sys.path.insert(0, str(REPO))
        import install_webui as iw  # only here: the QEMU gates import this module too
        key = self.dir / "key"
        key.touch()
        seen = []
        # main() as far as the hub, so the defaults are the installer's own
        with mock.patch.object(iw.Installer, "run", lambda installer: seen.append(installer) or 0):
            self.assertEqual(iw.main(["--hub-host", "192.0.2.1", "--key-path", str(key), "--no-prompt",
                                      "--clean-install", "--dropbearmulti", str(DROPBEAR)]), 0)
        installer = seen[0]
        installer.hub_id, installer.is_kernel6 = "12345678", True
        installer.build_inventory()

        res, built = self._build_from("fresh", {}, b'{"mode":3,"remoteId":12345678}')
        for cand in installer.candidates:
            with self.subTest(dest=cand.dest):
                hit = built.get("upper" + cand.dest)
                self.assertIsNotNone(hit)
                self.assertEqual(stat.S_IMODE(hit[1].mode), int(cand.mode, 8))
                self.assertTrue(hit[1].data == cand.data(), "the contents differ")
        self.assertEqual(sorted("/" + rel for rel in res["setupFilesCreated"]),
                         sorted(c.dest for c in installer.candidates if c.kind == "config"))
        self.assertEqual(res["warnings"], [])

    def test_setup_files_already_there_are_kept(self):
        mine = {
            "data/codex/hub_id": b"87654321\n",
            "data/codex/cloud_blocker.conf": b"0\n",
            "data/codexmqtt/config.json": b'{"enabled":true,"broker":{"host":"192.0.2.9"}}\n',
            "etc/tdeenable": b"1",
            "pkg/codexactivity/manifest.json": b'{"plugin":"codexactivity","mine":1}\n',
            "pkg/codexmqtt/manifest.json": b'{"plugin":"codexmqtt","mine":1}\n',
        }
        res, built = self._build_from("from2x", mine, b'{"remoteId":12345678}')
        for path, data in mine.items():
            node = built.get("upper/" + path)[1]
            self.assertEqual((node.data, stat.S_IMODE(node.mode)), (data, 0o640), path)
        # The one file a hub from any released 2.x lacks: none of them knew this plugin.
        self.assertEqual(res["setupFilesCreated"], ["pkg/haautomation/manifest.json"])

    def test_hub_id_is_never_invented(self):
        for name, preferences in (
            ("absent", None), ("empty", b"{}"), ("broken", b"{"), ("list", b"[]"),
            ("null", b'{"remoteId":null}'), ("bool", b'{"remoteId":true}'), ("float", b'{"remoteId":12345678.0}'),
            ("short", b'{"remoteId":123}'), ("negative", b'{"remoteId":-12345678}'),
            ("words", b'{"remoteId":"abcd1234"}'), ("zeros", b'{"remoteId":"00000000"}'),
            ("account", b'{"accountId":12345678,"cloudAuth":"svcs;12345678;87654321;t"}'),
        ):
            with self.subTest(case=name):
                res, built = self._build_from(name, {}, preferences)
                self.assertIsNone(built.get("upper/data/codex/hub_id"))
                self.assertTrue([w for w in res["warnings"] if "hub_id" in w])
        # The stock setup code stores what the phone app sent, so the ID can be quoted.
        _res, built = self._build_from("quoted", {}, b'{"remoteId":"12345678"}')
        self.assertEqual(built.get("upper/data/codex/hub_id")[1].data, b"12345678\n")

    def test_a_whiteout_does_not_hide_a_setup_file(self):
        _res, built = self._build_from("whiteout", {"pkg/codexmqtt/.wh.manifest.json": b""})
        self.assertEqual(built.get("upper/pkg/codexmqtt/manifest.json")[1].data, b'{"plugin":"codexmqtt"}\n')

    def test_8_determinism(self):
        src = _build_synthetic_stock_tree()
        b = _write_step0_backup(self.dir / "det", _pack_to_5m(src))
        out1 = self.dir / "det1.jffs2"
        out2 = self.dir / "det2.jffs2"
        r1, _ = self._run_build(b, out1)
        r2, _ = self._run_build(b, out2)
        self.assertEqual(r1["sha256"], r2["sha256"])
        self.assertEqual(out1.read_bytes(), out2.read_bytes())

    def test_9_floor_refusal(self):
        src = _build_synthetic_stock_tree()
        # Add ~1.8 MiB of incompressible random-looking data (deterministic PRNG)
        # so post-D27 + payload free space drops just below 1,536 KiB.
        import random
        rng = random.Random(12345)
        blob = rng.randbytes(1_850_000)
        _add_file(src, "data/resources/big.bin", blob, 0o644)
        b = _write_step0_backup(self.dir / "floor", _pack_to_5m(src))
        out = self.dir / "floor.jffs2"
        with self.assertRaisesRegex(bmm.MigratedMtd4Error, "1536|floor"):
            self._run_build(b, out)
        self.assertFalse(out.exists())

    def test_extra_edge_cases_and_manifest_payload(self):
        # Short / unchanged / oversized-single-line last-boot.log
        short_log = b"ok\nline2\n"
        self.assertEqual(bmm._cap_breadcrumb(short_log), short_log)
        self.assertEqual(bmm._cap_breadcrumb(b"x" * 40000), b"")

        src = _build_synthetic_stock_tree()
        src_tar = _make_tar_from_tree(src)
        raw_5m = _pack_to_5m(src)

        # node_crc and data_crc corruption refused
        first_tot = struct.unpack_from(">I", raw_5m, 16)[0]
        bad_node = bytearray(raw_5m)
        bad_node[12 + 64] ^= 0x01  # inode node_crc
        b = _write_step0_backup(self.dir / "badnode", bytes(bad_node), data_tar_bytes=src_tar)
        with self.assertRaisesRegex(bmm.MigratedMtd4Error, "crc"):
            self._run_build(b)
        bad_data = bytearray(raw_5m)
        if first_tot > 68:
            bad_data[12 + 68] ^= 0x01
        else:
            bad_data[12 + 60] ^= 0x01
        b = _write_step0_backup(self.dir / "baddata", bytes(bad_data), data_tar_bytes=src_tar)
        with self.assertRaisesRegex(bmm.MigratedMtd4Error, "crc"):
            self._run_build(b)

        # authorized_keys symlink refused
        ak_t = bmm.Jffs2Tree()
        _add_symlink(ak_t, "home/root/.ssh/authorized_keys", "/tmp/k")
        b = _write_step0_backup(self.dir / "aksym", _pack_to_5m(ak_t))
        with self.assertRaisesRegex(bmm.MigratedMtd4Error, "authorized_keys"):
            self._run_build(b)

        # Kept symlink targeting /data/rootssh refused
        rs_t = bmm.Jffs2Tree()
        _add_symlink(rs_t, "data/codex/evil-link", "/data/rootssh/bin/dropbearmulti")
        b = _write_step0_backup(self.dir / "rslink", _pack_to_5m(rs_t))
        with self.assertRaisesRegex(bmm.MigratedMtd4Error, "rootssh"):
            self._run_build(b)

        # Extracted release payload with melodious-update.json (usb-net excluded)
        rel_dir = self.dir / "release-ext"
        shutil.copytree(REPO / "payload", rel_dir / "payload")
        files_meta = []
        for rel, (dest, mode, tier) in release.HUB_FILES.items():
            raw = (rel_dir / rel).read_bytes()
            files_meta.append({
                "path": rel, "dest": dest, "mode": mode, "tier": tier,
                "size": len(raw), "sha256": _sha256(raw),
            })
        (rel_dir / "melodious-update.json").write_text(json.dumps({
            "version": "3.0.0-test",
            "hub": {"files": files_meta},
        }))
        b_ok = _write_step0_backup(self.dir / "relbkp", raw_5m)
        out_ok = self.dir / "rel-out.jffs2"
        rep = bmm.build_migrated_mtd4(
            b_ok, rel_dir, DROPBEAR, out_ok,
            dropbear_pin_path=DROPBEAR_PIN,
            allow_unknown_stock_hashes=True,
        )
        self.assertEqual(rep["payloadVersion"], "3.0.0-test")
        # Tamper a file listed in melodious-update.json -> refused
        (rel_dir / "payload/scripts/init.sh").write_bytes(b"tampered")
        out_bad = self.dir / "rel-bad.jffs2"
        with self.assertRaisesRegex(bmm.MigratedMtd4Error, "melodious-update.json"):
            bmm.build_migrated_mtd4(
                b_ok, rel_dir, DROPBEAR, out_bad,
                dropbear_pin_path=DROPBEAR_PIN,
                allow_unknown_stock_hashes=True,
            )
        self.assertFalse(out_bad.exists())

        # CLI smoke test
        rc = bmm.main([
            "--backup", str(b_ok), "--payload-dir", str(REPO),
            "--dropbear", str(DROPBEAR), "--dropbear-pin", str(DROPBEAR_PIN),
            "--out", str(self.dir / "cli.jffs2"), "--skip-known-hash-check",
        ])
        self.assertEqual(rc, 0)
        self.assertTrue((self.dir / "cli.jffs2.sha256").is_file())
        self.assertTrue((self.dir / "cli.jffs2.report.json").is_file())


def _backup_wrapper(tmp: Path, real_dir: Path, name: str,
                    starting_state: str, osrelease: str) -> Path:
    mtd4_bytes = (real_dir / "mtd4.bin").read_bytes()
    return _write_step0_backup(
        tmp / name,
        mtd4_bytes,
        starting_state=starting_state,
        osrelease=osrelease,
        real_dir=real_dir,
    )


@unittest.skipUnless((BACKUP_HUB1 / "mtd4.bin").is_file(), "Hub 1 local backup absent")
class RealHub1BackupTest(unittest.TestCase):
    def test_hub1_migrates_offline_preserving_live_inventory(self):
        with tempfile.TemporaryDirectory() as tmp:
            td = Path(tmp)
            bkp = _backup_wrapper(td, BACKUP_HUB1, "hub1", "stock-2.6.31", "2.6.31-g89d565c")
            out = td / "hub1-migrated.jffs2"
            res = bmm.build_migrated_mtd4(bkp, REPO, DROPBEAR, out,
                                          dropbear_pin_path=DROPBEAR_PIN)
            built = bmm.parse_jffs2(out.read_bytes())
            self.assertEqual(sorted(k.decode() for k in built.children[1]), ["upper", "work"])
            self.assertEqual(res["legacyTvKept"], {"webos": True, "androidtv": True})
            self.assertGreaterEqual(res["estimatedFreeKiB"], 1536)
            self.assertIsNotNone(built.get("upper/data/codex/bin/hal_remotes"))
            self.assertIsNotNone(built.get("upper/data/codex/bin/codex_webos"))
            self.assertIsNotNone(built.get("upper/data/codex/bin/codex_androidtv"))
            self.assertIsNotNone(built.get("upper/home/root/.ssh/authorized_keys"))
            self.assertIsNone(built.get("upper/data/codex/bin/busybox-extra"))
            self.assertIsNone(built.get("upper/data/codex/modules"))
            self.assertEqual(built.get("upper/etc/usagelog")[1].data, b"")
            # Round-trip exact SHA-256 check on Hub 1 DeviceList/Settings without printing contents
            orig = bmm.parse_jffs2((BACKUP_HUB1 / "mtd4.bin").read_bytes())
            for rel in ("data/resources/DeviceList.json", "data/resources/Settings.json",
                        "data/codex/bin/hal_remotes", "home/root/.ssh/authorized_keys"):
                self.assertEqual(_sha256(built.get("upper/" + rel)[1].data),
                                 _sha256(orig.get(rel)[1].data), rel)


@unittest.skipUnless((BACKUP_HUB2_STOCK / "mtd4.bin").is_file(), "Hub 2 stock backup absent")
class RealHub2StockBackupTest(unittest.TestCase):
    def test_hub2_stock_drops_codexssh_stage_and_rootssh(self):
        with tempfile.TemporaryDirectory() as tmp:
            td = Path(tmp)
            bkp = _backup_wrapper(td, BACKUP_HUB2_STOCK, "hub2s", "stock-2.6.31", "2.6.31-g89d565c")
            out = td / "hub2s-migrated.jffs2"
            res = bmm.build_migrated_mtd4(bkp, REPO, DROPBEAR, out,
                                          dropbear_pin_path=DROPBEAR_PIN)
            built = bmm.parse_jffs2(out.read_bytes())
            self.assertEqual(res["legacyTvKept"], {"webos": False, "androidtv": False})
            self.assertGreaterEqual(res["estimatedFreeKiB"], 1536)
            self.assertIsNone(built.get("upper/data/rootssh"))
            for name in built.children.get(built.get("upper/data")[0], {}):
                self.assertFalse(name.startswith(b"codexssh_"))


@unittest.skipUnless((BACKUP_HUB2_K6S1E / "mtd4.bin").is_file(), "Hub 2 k6s1e backup absent")
class RealHub2K6s1eBackupTest(unittest.TestCase):
    def test_hub2_k6s1e_two_slot_drops_cache_origin_and_keeps_androidtv(self):
        with tempfile.TemporaryDirectory() as tmp:
            td = Path(tmp)
            bkp = _backup_wrapper(td, BACKUP_HUB2_K6S1E, "hub2k6", "two-slot-6.18", "6.18.65")
            out = td / "hub2k6-migrated.jffs2"
            res = bmm.build_migrated_mtd4(bkp, REPO, DROPBEAR, out,
                                          dropbear_pin_path=DROPBEAR_PIN,
                                          allow_unknown_stock_hashes=True)
            built = bmm.parse_jffs2(out.read_bytes())
            self.assertEqual(res["legacyTvKept"], {"webos": False, "androidtv": True})
            self.assertGreaterEqual(res["estimatedFreeKiB"], 1536)
            self.assertIsNone(built.get("upper/cache"))
            self.assertIsNone(built.get("upper/data/rootssh"))
            self.assertIsNotNone(built.get("upper/data/codex/bin/codex_androidtv"))
            self.assertIsNone(built.get("upper/data/codex/bin/codex_webos"))
            for _rel, _ino, inode in built.walk():
                self.assertNotIn((5, b"overlay.origin"), inode.xattrs)


if __name__ == "__main__":
    unittest.main()
