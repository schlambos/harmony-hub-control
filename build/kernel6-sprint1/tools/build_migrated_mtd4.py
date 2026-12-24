#!/usr/bin/env python3
"""Build Layout R's migrated mtd4 JFFS2 image locally from a Step 0 backup.

Pure Python 3 standard library only: reads the owner's verified Step 0 backup
folder strictly read-only (treating mtd4.bin as authoritative on both
stock-2.6.31 and two-slot-6.18 starting states), cross-checks non-volatile
/data/* regular files against data-backup.tar, applies the D27 keep/drop rules
and legacy TV offline preservation rule, installs the 3.0 payload once under
/upper/ (excluding payload/modules/usb-net/* and verifying the separately
supplied pinned dropbearmulti), leaves /work/ empty, writes a deterministic
big-endian JFFS2 image (no summary nodes), enforces the 1,536 KiB free-space
floor, round-trip verifies the written image, and writes <out>.sha256 and
<out>.report.json.

  build_migrated_mtd4.py --backup <step0-dir> --payload-dir <dir> \
      --dropbear <dropbearmulti> --out <outside-backup>/mtd4-layout-r.jffs2
"""

from __future__ import annotations

import argparse
import ast
import fnmatch
import hashlib
import json
import os
import posixpath
import re
import stat
import struct
import sys
import tarfile
import zlib
from pathlib import Path

BUILDER_VERSION = 1

LAYOUT_R_MTD4_BYTES = 5_832_704  # 89 * 64 KiB eraseblocks
LAYOUT_R_MTD4_KIB = 5696
DEFAULT_FLOOR_KIB = 1536
ERASEBLOCK_SIZE = 65536
PAGE_SIZE = 4096
GC_RESERVE_BLOCKS = 4
SOURCE_DATE_EPOCH = 1_796_428_800
BREADCRUMB_MAX_BYTES = 32768
MIGRATION_RECORD_PATH = "data/codex/layout-r-migration.json"

REPO_ROOT = Path(__file__).resolve().parents[3]
DEFAULT_DROPBEAR_PIN = REPO_ROOT / "build" / "pins" / "dropbearmulti"

STOCK_PARTITIONS = (
    (0, "mtd0", "mtd0.bin", 0x000000, 0x010000, "u-boot"),
    (1, "mtd1", "mtd1.bin", 0x010000, 0x0F0000, "kernel"),
    (2, "mtd2", "mtd2.bin", 0x100000, 0x0F0000, "kernel2"),
    (3, "mtd3", "mtd3.bin", 0x1F0000, 0x400000, "root"),
    (4, "mtd4", "mtd4.bin", 0x5F0000, 0x500000, "data"),
    (5, "mtd5", "mtd5.bin", 0xAF0000, 0x500000, "cache"),
    (6, "mtd6", "mtd6.bin", 0xFF0000, 0x010000, "mfg"),
)
KNOWN_MTD0_SHA256 = frozenset((
    "a9be175ce0730171fc6cdf1a01f9b07c983d9099637cbd7a3a4d47238188115a",
))
KNOWN_MTD3_SHA256 = frozenset((
    "795dfddfccebbf04438c0d59cbf7bbd99ba2bef6e17805e418424cedb163b053",
))
SAFE_MTD_DEV_RE = re.compile(r"^/dev/mtd[0-6](?:ro)?$")

JFFS2_MAGIC = 0x1985
JFFS2_OLD_MAGIC = 0x1984
JFFS2_WRONG_ENDIAN = 0x8519
JFFS2_EMPTY_MAGIC = 0xFFFF
JFFS2_NODE_ACCURATE = 0x2000
JFFS2_COMPAT_MASK = 0xC000
JFFS2_FEATURE_INCOMPAT = 0xC000
JFFS2_NODETYPE_DIRENT = 0xE001
JFFS2_NODETYPE_INODE = 0xE002
JFFS2_NODETYPE_CLEANMARKER = 0x2003
JFFS2_NODETYPE_PADDING = 0x2004
JFFS2_NODETYPE_SUMMARY = 0xE006
JFFS2_NODETYPE_XATTR = 0xE008
JFFS2_NODETYPE_XREF = 0xE009
JFFS2_CLEANMARKER = struct.pack(">HHII", JFFS2_MAGIC, JFFS2_NODETYPE_CLEANMARKER, 12, 0xF060DC98)

JFFS2_COMPR_NONE = 0x00
JFFS2_COMPR_ZERO = 0x01
JFFS2_COMPR_RTIME = 0x02
JFFS2_COMPR_ZLIB = 0x06

JFFS2_XPREFIX_TRUSTED = 5
XATTR_DELETE_MARKER = 0x80000000
XREF_DELETE_MARKER = 0x00000001
XATTR_OPAQUE_KEY = (JFFS2_XPREFIX_TRUSTED, b"overlay.opaque")
XATTR_ORIGIN_KEY = (JFFS2_XPREFIX_TRUSTED, b"overlay.origin")

DT_BY_IFMT = {
    stat.S_IFIFO: 1,
    stat.S_IFCHR: 2,
    stat.S_IFDIR: 4,
    stat.S_IFBLK: 6,
    stat.S_IFREG: 8,
    stat.S_IFLNK: 10,
    stat.S_IFSOCK: 12,
}

CONTROL_ROOT_ENTRIES = frozenset((
    b"work",
    b".k6-migration-resolve",
    b".k6-migration-resolve.new",
    b"RESTORE_REQUEST",
))
CRITICAL_RESOURCE_JSONS = (
    "data/resources/DeviceList.json",
    "data/resources/ActivityList.json",
    "data/resources/MapList.json",
    "data/resources/FunctionList.json",
    "data/resources/ProtocolList.json",
    "data/resources/AutomationConfig.json",
    "data/resources/Settings.json",
)
DROP_EXACT_A = frozenset((
    "data/codex/bin/busybox-extra",
    "data/codex/bin/k6-insmod",
    "data/codex/bin/k6-loop",
    "data/codex/bin/MANIFEST.txt",
    "data/codex/update_state.conf",
))
LEGACY_TV_DAEMONS = {
    "webos": ("com.melodious.webos", ("data/codex/bin/codex_webos", "data/codex/webos_service.sh")),
    "androidtv": ("com.melodious.androidtv", ("data/codex/bin/codex_androidtv", "data/codex/androidtv_service.sh")),
}
PAYLOAD_WIRING_DIRS = (
    ("data/codex/bin", 0o755),
    ("etc/dropbear", 0o755),
    ("home/root/.ssh", 0o700),
    ("data/codexmqtt", 0o755),
    ("pkg/codexactivity", 0o755),
    ("pkg/codexmqtt", 0o755),
    ("pkg/haautomation", 0o755),
)
# What a first install by install_webui.py writes besides HUB_FILES (a test compares the two). A hub that never
# ran 2.x has none of these, and no released 2.x wrote haautomation's. Written only where missing.
SETUP_FILES = (
    ("etc/tdeenable", 0o644, b"1\n"),
    ("data/codex/cloud_blocker.conf", 0o644, b"1\n"),
    ("data/codexmqtt/config.json", 0o600,  # MQTT off
     b'{"enabled":false,"name":"Harmony Hub","clientId":"harmony-local-mqtt","baseTopic":"harmony/hub",'
     b'"discoveryPrefix":"homeassistant","haDiscovery":true,"pollSeconds":10,"keepAlive":60,'
     b'"broker":{"host":"","port":1883,"username":"","password":""}}\n'),
    ("pkg/codexactivity/manifest.json", 0o644, b'{"plugin":"codexactivity"}\n'),
    ("pkg/codexmqtt/manifest.json", 0o644, b'{"plugin":"codexmqtt"}\n'),
    ("pkg/haautomation/manifest.json", 0o644, b'{"plugin":"haautomation"}\n'),
)
HUB_ID_PATH = "data/codex/hub_id"
PREFERENCES_PATH = "data/luaworks/provision/preferences"
FULL_BACKUP_RE = re.compile(r"^\d{8}_\d{6}$")
SETTINGS_BACKUP_RE = re.compile(r"^settings_\d{8}_\d{6}$")
HANDOFF_RE = re.compile(r"^webui-handoff-\d{8}-\d{6}$")
CODEXSSH_STAGE_RE = re.compile(r"^data/codexssh_[^/]+_stage(?:/|$)")
CODEXSSH_KEYCHECK_RE = re.compile(r"^data/codexssh_[^/]+_keycheck\.txt$")
PKG_CODEXSSH_RE = re.compile(r"^pkg/codexssh_[^/]+(?:/|$)")
BUNDLED_STAMP_RE = re.compile(r"^data/codex/plugins/bundled/[^/]+\.stamp$")
PASSWD_BAK_RE = re.compile(r"^etc/passwd\.bak\.[^/]+$")


class MigratedMtd4Error(Exception):
    """Plain refusal raised before writing any output image."""


def _pad4(n: int) -> int:
    return (n + 3) & ~3


def _jcrc(data: bytes) -> int:
    return (zlib.crc32(data, 0xFFFFFFFF) ^ 0xFFFFFFFF) & 0xFFFFFFFF


def _sha256(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _md5(data: bytes) -> str:
    return hashlib.md5(data).hexdigest()


def _decode_dev(raw: bytes) -> tuple[int, int]:
    if len(raw) == 2:
        (val,) = struct.unpack(">H", raw)
        return (val >> 8) & 0xFF, val & 0xFF
    if len(raw) == 4:
        (val,) = struct.unpack(">I", raw)
        return (val & 0xFFF00) >> 8, (val & 0xFF) | ((val >> 12) & 0xFFF00)
    raise MigratedMtd4Error(f"corrupt JFFS2 device node payload length {len(raw)}")


def _encode_dev(major: int, minor: int) -> bytes:
    if 0 <= major < 256 and 0 <= minor < 256:
        return struct.pack(">H", (major << 8) | minor)
    val = (minor & 0xFF) | ((major & 0xFFF) << 8) | ((minor & 0xFFF00) << 12)
    return struct.pack(">I", val)


def _rtime_decompress(src: bytes, destlen: int) -> bytes:
    positions = [0] * 256
    out = bytearray()
    pos = 0
    src_len = len(src)
    while len(out) < destlen:
        if pos + 2 > src_len:
            raise MigratedMtd4Error("corrupt JFFS2 rtime stream: truncated")
        value = src[pos]
        repeat = src[pos + 1]
        pos += 2
        out.append(value)
        back = positions[value]
        positions[value] = len(out)
        if repeat:
            if len(out) + repeat > destlen:
                raise MigratedMtd4Error("corrupt JFFS2 rtime stream: overrun")
            for _ in range(repeat):
                if back >= len(out):
                    raise MigratedMtd4Error("corrupt JFFS2 rtime stream: bad back-reference")
                out.append(out[back])
                back += 1
    return bytes(out)


def _jffs2_decompress(compr: int, cdata: bytes, dsize: int) -> bytes:
    if compr == JFFS2_COMPR_NONE:
        if len(cdata) != dsize:
            raise MigratedMtd4Error("corrupt JFFS2 NONE node: size mismatch")
        return cdata
    if compr == JFFS2_COMPR_ZERO:
        if cdata:
            raise MigratedMtd4Error("corrupt JFFS2 ZERO node: unexpected payload")
        return b"\x00" * dsize
    if compr == JFFS2_COMPR_RTIME:
        return _rtime_decompress(cdata, dsize)
    if compr == JFFS2_COMPR_ZLIB:
        try:
            out = zlib.decompress(cdata)
        except zlib.error as exc:
            raise MigratedMtd4Error(f"corrupt JFFS2 zlib node: {exc}") from exc
        if len(out) != dsize:
            raise MigratedMtd4Error("corrupt JFFS2 zlib node: decompressed size mismatch")
        return out
    raise MigratedMtd4Error(f"unsupported JFFS2 compression id {compr}")


def _kind_name(mode: int) -> str:
    fmt = stat.S_IFMT(mode)
    return {
        stat.S_IFDIR: "dir",
        stat.S_IFREG: "file",
        stat.S_IFLNK: "symlink",
        stat.S_IFCHR: "chrdev",
        stat.S_IFBLK: "blkdev",
        stat.S_IFIFO: "fifo",
        stat.S_IFSOCK: "socket",
    }.get(fmt, f"unknown:{fmt:#o}")


class Jffs2Inode:
    __slots__ = ("ino", "mode", "uid", "gid", "mtime", "atime", "ctime", "data", "rdev", "xattrs")

    def __init__(
        self,
        ino: int,
        mode: int,
        *,
        uid: int = 0,
        gid: int = 0,
        mtime: int = SOURCE_DATE_EPOCH,
        atime: int = SOURCE_DATE_EPOCH,
        ctime: int = SOURCE_DATE_EPOCH,
        data: bytes = b"",
        rdev: tuple[int, int] = (0, 0),
        xattrs: dict[tuple[int, bytes], bytes] | None = None,
    ):
        self.ino = ino
        self.mode = mode
        self.uid = uid
        self.gid = gid
        self.mtime = mtime
        self.atime = atime
        self.ctime = ctime
        self.data = data
        self.rdev = rdev
        self.xattrs = dict(xattrs) if xattrs else {}


class Jffs2Tree:
    """In-memory JFFS2 filesystem graph supporting hardlinks, specials, and xattrs."""

    def __init__(self) -> None:
        self.inodes: dict[int, Jffs2Inode] = {1: Jffs2Inode(1, stat.S_IFDIR | 0o755)}
        self.children: dict[int, dict[bytes, int]] = {1: {}}
        self._next_ino = 2

    def add_inode(
        self,
        mode: int,
        *,
        ino: int | None = None,
        uid: int = 0,
        gid: int = 0,
        mtime: int = SOURCE_DATE_EPOCH,
        atime: int = SOURCE_DATE_EPOCH,
        ctime: int = SOURCE_DATE_EPOCH,
        data: bytes = b"",
        rdev: tuple[int, int] = (0, 0),
        xattrs: dict[tuple[int, bytes], bytes] | None = None,
    ) -> int:
        if ino is None:
            while self._next_ino in self.inodes:
                self._next_ino += 1
            ino = self._next_ino
            self._next_ino += 1
        elif ino >= self._next_ino:
            self._next_ino = ino + 1
        self.inodes[ino] = Jffs2Inode(
            ino, mode, uid=uid, gid=gid, mtime=mtime, atime=atime, ctime=ctime,
            data=data, rdev=rdev, xattrs=xattrs,
        )
        if stat.S_ISDIR(mode):
            self.children.setdefault(ino, {})
        return ino

    def link(self, pino: int, name: bytes, ino: int) -> None:
        self.children.setdefault(pino, {})[name] = ino

    def ensure_dir(self, rel_path: str, mode: int = 0o755, uid: int = 0, gid: int = 0) -> int:
        cur = 1
        for part in [p for p in rel_path.strip("/").split("/") if p]:
            key = part.encode("utf-8", "surrogateescape")
            child = self.children.setdefault(cur, {}).get(key)
            if child is None:
                child = self.add_inode(stat.S_IFDIR | mode, uid=uid, gid=gid)
                self.children[cur][key] = child
            elif not stat.S_ISDIR(self.inodes[child].mode):
                raise MigratedMtd4Error(f"path component is not a directory: {rel_path}")
            cur = child
        return cur

    def get(self, rel_path: str) -> tuple[int, Jffs2Inode] | None:
        cur = 1
        parts = [p for p in rel_path.strip("/").split("/") if p]
        for part in parts:
            node = self.inodes.get(cur)
            if node is None or not stat.S_ISDIR(node.mode):
                return None
            key = part.encode("utf-8", "surrogateescape")
            nxt = self.children.get(cur, {}).get(key)
            if nxt is None:
                return None
            cur = nxt
        node = self.inodes.get(cur)
        return (cur, node) if node is not None else None

    def walk(self, start_ino: int = 1, prefix: str = ""):
        seen_dirs: set[int] = set()

        def _rec(ino: int, path: str):
            inode = self.inodes[ino]
            if path:
                yield path, ino, inode
            if stat.S_ISDIR(inode.mode):
                if ino in seen_dirs:
                    raise MigratedMtd4Error(f"directory cycle detected at {path or '/'}")
                seen_dirs.add(ino)
                for name in sorted(self.children.get(ino, {})):
                    label = name.decode("utf-8", "surrogateescape")
                    child_path = f"{path}/{label}" if path else label
                    yield from _rec(self.children[ino][name], child_path)
                seen_dirs.discard(ino)

        yield from _rec(start_ino, prefix)


def tree_manifest(tree: Jffs2Tree) -> dict[str, tuple]:
    """Canonical path manifest including hardlink identity and xattrs."""
    link_names: dict[int, str] = {}
    out: dict[str, tuple] = {}
    for rel, ino, inode in tree.walk():
        kind = _kind_name(inode.mode)
        if kind == "file":
            payload: object = (len(inode.data), _sha256(inode.data))
        elif kind == "symlink":
            payload = inode.data
        elif kind in ("chrdev", "blkdev"):
            payload = inode.rdev
        else:
            payload = None
        group = link_names.setdefault(ino, rel)
        out[rel] = (kind, inode.mode, inode.uid, inode.gid, payload, group, tuple(sorted(inode.xattrs.items())))
    return out


# --------------------------------------------------------------------------
# Strict big-endian JFFS2 reader
# --------------------------------------------------------------------------

def parse_jffs2(data: bytes, eraseblock_size: int = ERASEBLOCK_SIZE) -> Jffs2Tree:
    if len(data) < 4:
        raise MigratedMtd4Error("JFFS2 image is too short")
    (first_magic,) = struct.unpack_from(">H", data, 0)
    if first_magic == JFFS2_WRONG_ENDIAN:
        raise MigratedMtd4Error("wrong-endian JFFS2 image (expected big-endian 0x1985)")
    if first_magic == JFFS2_OLD_MAGIC:
        raise MigratedMtd4Error("unsupported legacy JFFS2 magic 0x1984")
    if first_magic not in (JFFS2_MAGIC, JFFS2_EMPTY_MAGIC):
        raise MigratedMtd4Error(f"invalid JFFS2 big-endian magic {first_magic:#06x}")
    if len(data) % eraseblock_size != 0:
        raise MigratedMtd4Error(f"JFFS2 image length {len(data)} is not eraseblock-aligned")

    dirents: dict[tuple[int, bytes], tuple[int, int]] = {}  # (pino, name) -> (version, ino)
    inode_nodes: dict[int, list[tuple]] = {}
    xattr_nodes: dict[int, tuple[int, int, bytes, bytes]] = {}  # xid -> (ver, xprefix, xname, val)
    xref_nodes: dict[tuple[int, int], int] = {}  # (ino, xid) -> xseqno

    for eb_start in range(0, len(data), eraseblock_size):
        eb_end = eb_start + eraseblock_size
        off = eb_start
        while off + 4 <= eb_end:
            magic, nodetype = struct.unpack_from(">HH", data, off)
            if magic == JFFS2_EMPTY_MAGIC:
                if data[off:eb_end] != b"\xff" * (eb_end - off):
                    raise MigratedMtd4Error(f"unexpected non-0xFF bytes after 0xFFFF at {off:#x}")
                break
            if magic == JFFS2_WRONG_ENDIAN:
                raise MigratedMtd4Error(f"wrong-endian JFFS2 node at {off:#x}")
            if magic != JFFS2_MAGIC:
                raise MigratedMtd4Error(f"corrupt JFFS2 magic {magic:#06x} at {off:#x}")
            if off + 12 > eb_end:
                raise MigratedMtd4Error(f"truncated JFFS2 node header at {off:#x}")
            totlen, hdr_crc = struct.unpack_from(">II", data, off + 4)
            step = _pad4(totlen)
            if totlen < 12 or off + step > eb_end:
                raise MigratedMtd4Error(f"invalid JFFS2 node length {totlen} at {off:#x}")

            if (nodetype & JFFS2_NODE_ACCURATE) == 0:
                off += step
                continue

            if _jcrc(data[off:off + 8]) != hdr_crc:
                raise MigratedMtd4Error(f"JFFS2 hdr_crc mismatch at {off:#x}")

            if nodetype == JFFS2_NODETYPE_CLEANMARKER:
                if totlen != 12:
                    raise MigratedMtd4Error(f"bad CLEANMARKER length {totlen} at {off:#x}")
            elif nodetype == JFFS2_NODETYPE_PADDING:
                pass
            elif nodetype == JFFS2_NODETYPE_SUMMARY:
                if totlen < 32:
                    raise MigratedMtd4Error(f"short JFFS2 SUMMARY node at {off:#x}")
                node_crc = struct.unpack_from(">I", data, off + 28)[0]
                if _jcrc(data[off:off + 28]) != node_crc:
                    raise MigratedMtd4Error(f"JFFS2 SUMMARY node_crc mismatch at {off:#x}")
            elif nodetype == JFFS2_NODETYPE_DIRENT:
                if totlen < 40:
                    raise MigratedMtd4Error(f"short JFFS2 DIRENT node at {off:#x}")
                pino, ver, ino, _mctime, nsize, _dt, _u0, _u1, node_crc, name_crc = struct.unpack_from(
                    ">IIIIBBBBII", data, off + 12)
                if totlen != 40 + nsize or nsize == 0:
                    raise MigratedMtd4Error(f"corrupt JFFS2 DIRENT length at {off:#x}")
                name = data[off + 40:off + 40 + nsize]
                if _jcrc(data[off:off + 32]) != node_crc:
                    raise MigratedMtd4Error(f"JFFS2 DIRENT node_crc mismatch at {off:#x}")
                if _jcrc(name) != name_crc:
                    raise MigratedMtd4Error(f"JFFS2 DIRENT name_crc mismatch at {off:#x}")
                key = (pino, name)
                prev = dirents.get(key)
                if prev is None or ver >= prev[0]:
                    dirents[key] = (ver, ino)
            elif nodetype == JFFS2_NODETYPE_INODE:
                if totlen < 68:
                    raise MigratedMtd4Error(f"short JFFS2 INODE node at {off:#x}")
                (ino, ver, mode, uid, gid, isize, atime, mtime, ctime,
                 foff, csize, dsize, compr, _ucompr, _flags, data_crc, node_crc) = struct.unpack_from(
                    ">IIIHHIIIIIIIBBHII", data, off + 12)
                if totlen != 68 + csize:
                    raise MigratedMtd4Error(f"corrupt JFFS2 INODE length at {off:#x}")
                cdata = data[off + 68:off + 68 + csize]
                if _jcrc(data[off:off + 60]) != node_crc:
                    raise MigratedMtd4Error(f"JFFS2 INODE node_crc mismatch at {off:#x}")
                if _jcrc(cdata) != data_crc:
                    raise MigratedMtd4Error(f"JFFS2 INODE data_crc mismatch at {off:#x}")
                inode_nodes.setdefault(ino, []).append(
                    (ver, mode, uid, gid, isize, atime, mtime, ctime, foff, dsize, compr, cdata))
            elif nodetype == JFFS2_NODETYPE_XATTR:
                if totlen < 32:
                    raise MigratedMtd4Error(f"short JFFS2 XATTR node at {off:#x}")
                xid, ver, xprefix, nlen, vlen, data_crc, node_crc = struct.unpack_from(
                    ">IIBBHII", data, off + 12)
                dlen = nlen + 1 + vlen
                if totlen != _pad4(32 + dlen):
                    raise MigratedMtd4Error(f"corrupt JFFS2 XATTR length at {off:#x}")
                payload = data[off + 32:off + 32 + dlen]
                if _jcrc(data[off:off + 28]) != node_crc:
                    raise MigratedMtd4Error(f"JFFS2 XATTR node_crc mismatch at {off:#x}")
                if _jcrc(payload) != data_crc:
                    raise MigratedMtd4Error(f"JFFS2 XATTR data_crc mismatch at {off:#x}")
                if payload[nlen:nlen + 1] != b"\x00":
                    raise MigratedMtd4Error(f"corrupt JFFS2 XATTR separator at {off:#x}")
                prev = xattr_nodes.get(xid)
                if prev is None or (ver & ~XATTR_DELETE_MARKER) >= (prev[0] & ~XATTR_DELETE_MARKER):
                    xattr_nodes[xid] = (ver, xprefix, payload[:nlen], payload[nlen + 1:])
            elif nodetype == JFFS2_NODETYPE_XREF:
                if totlen != 28:
                    raise MigratedMtd4Error(f"corrupt JFFS2 XREF length {totlen} at {off:#x}")
                ino, xid, xseqno, node_crc = struct.unpack_from(">IIII", data, off + 12)
                if _jcrc(data[off:off + 24]) != node_crc:
                    raise MigratedMtd4Error(f"JFFS2 XREF node_crc mismatch at {off:#x}")
                key = (ino, xid)
                prev_seq = xref_nodes.get(key)
                if prev_seq is None or xseqno >= prev_seq:
                    xref_nodes[key] = xseqno
            elif (nodetype & JFFS2_COMPAT_MASK) == JFFS2_FEATURE_INCOMPAT:
                raise MigratedMtd4Error(f"unknown JFFS2 INCOMPAT nodetype {nodetype:#06x} at {off:#x}")
            off += step

    if 1 not in inode_nodes:
        inode_nodes[1] = [(
            1, stat.S_IFDIR | 0o755, 0, 0, 0,
            SOURCE_DATE_EPOCH, SOURCE_DATE_EPOCH, SOURCE_DATE_EPOCH,
            0, 0, JFFS2_COMPR_NONE, b"",
        )]

    # Build directory edges (live entries only) and find reachable inodes from root.
    raw_children: dict[int, dict[bytes, int]] = {}
    for (pino, name), (_ver, ino) in dirents.items():
        if ino == 0:
            continue
        raw_children.setdefault(pino, {})[name] = ino

    reachable: set[int] = set()
    active_stack: set[int] = set()

    def _visit_inos(ino: int) -> None:
        if ino not in inode_nodes:
            raise MigratedMtd4Error(f"dangling JFFS2 dirent references missing inode {ino}")
        nodes = sorted(inode_nodes[ino], key=lambda item: item[0])
        mode = nodes[-1][1]
        is_dir = stat.S_ISDIR(mode)
        if is_dir and ino in active_stack:
            raise MigratedMtd4Error(f"cycle detected in JFFS2 directory graph at inode {ino}")
        if ino in reachable:
            if is_dir:
                raise MigratedMtd4Error(f"hardlinked directory detected at inode {ino}")
            return
        reachable.add(ino)
        if is_dir:
            active_stack.add(ino)
            for name in sorted(raw_children.get(ino, {})):
                _visit_inos(raw_children[ino][name])
            active_stack.discard(ino)

    _visit_inos(1)

    tree = Jffs2Tree()
    tree.inodes.clear()
    tree.children.clear()

    for ino in sorted(reachable):
        nodes = sorted(inode_nodes[ino], key=lambda item: item[0])
        _ver, mode, uid, gid, isize, atime, mtime, ctime = nodes[-1][:8]
        fmt = stat.S_IFMT(mode)
        data_out = b""
        rdev_out = (0, 0)
        if fmt == stat.S_IFREG:
            buf = bytearray()
            for item in nodes:
                n_isize, foff, dsize, compr, cdata = item[4], item[8], item[9], item[10], item[11]
                if dsize > 0:
                    chunk = _jffs2_decompress(compr, cdata, dsize)
                    end = foff + dsize
                    if end > len(buf):
                        buf.extend(b"\x00" * (end - len(buf)))
                    buf[foff:end] = chunk
                if n_isize < len(buf):
                    del buf[n_isize:]
            if len(buf) < isize:
                buf.extend(b"\x00" * (isize - len(buf)))
            data_out = bytes(buf)
        elif fmt == stat.S_IFLNK:
            item = nodes[-1]
            if item[9] > 0:
                data_out = _jffs2_decompress(item[10], item[11], item[9])
        elif fmt in (stat.S_IFCHR, stat.S_IFBLK):
            item = nodes[-1]
            raw_dev = _jffs2_decompress(item[10], item[11], item[9]) if item[9] > 0 else b""
            rdev_out = _decode_dev(raw_dev)
        tree.add_inode(
            mode, ino=ino, uid=uid, gid=gid, mtime=mtime, atime=atime, ctime=ctime,
            data=data_out, rdev=rdev_out,
        )

    for pino in sorted(reachable):
        if stat.S_ISDIR(tree.inodes[pino].mode):
            tree.children[pino] = dict(sorted(raw_children.get(pino, {}).items()))

    for (ino, xid), xseqno in sorted(xref_nodes.items()):
        if (xseqno & XREF_DELETE_MARKER) != 0 or ino not in tree.inodes:
            continue
        xd = xattr_nodes.get(xid)
        if xd is None or (xd[0] & XATTR_DELETE_MARKER) != 0:
            continue
        tree.inodes[ino].xattrs[(xd[1], xd[2])] = xd[3]

    return tree


# --------------------------------------------------------------------------
# Deterministic big-endian JFFS2 writer (no summary nodes)
# --------------------------------------------------------------------------

def _pack_inode_node(
    ino: int, ver: int, inode: Jffs2Inode, *,
    isize: int, offset: int, dsize: int, compr: int, cdata: bytes,
) -> bytes:
    totlen = 68 + len(cdata)
    hdr = struct.pack(">HHI", JFFS2_MAGIC, JFFS2_NODETYPE_INODE, totlen)
    hdr_crc = _jcrc(hdr)
    body = struct.pack(
        ">IIIHHIIIIIIIBBHI",
        ino, ver, inode.mode, inode.uid, inode.gid, isize,
        inode.atime, inode.mtime, inode.ctime,
        offset, len(cdata), dsize, compr, 0, 0, _jcrc(cdata),
    )
    prefix = hdr + struct.pack(">I", hdr_crc) + body
    node_crc = _jcrc(prefix[:-4])
    raw = prefix + struct.pack(">I", node_crc) + cdata
    return raw + b"\xff" * (_pad4(len(raw)) - len(raw))


def _pack_dirent_node(pino: int, ver: int, ino: int, name: bytes, dtype: int, mctime: int) -> bytes:
    if not (1 <= len(name) <= 254):
        raise MigratedMtd4Error(f"invalid JFFS2 filename length {len(name)}")
    totlen = 40 + len(name)
    hdr = struct.pack(">HHI", JFFS2_MAGIC, JFFS2_NODETYPE_DIRENT, totlen)
    hdr_crc = _jcrc(hdr)
    body = struct.pack(">IIIIBBBB", pino, ver, ino, mctime, len(name), dtype, 0, 0)
    prefix = hdr + struct.pack(">I", hdr_crc) + body
    node_crc = _jcrc(prefix)
    name_crc = _jcrc(name)
    raw = prefix + struct.pack(">II", node_crc, name_crc) + name
    return raw + b"\xff" * (_pad4(len(raw)) - len(raw))


def _pack_xattr_node(xid: int, ver: int, xprefix: int, xname: bytes, value: bytes) -> bytes:
    payload = xname + b"\x00" + value
    totlen = _pad4(32 + len(payload))
    hdr = struct.pack(">HHI", JFFS2_MAGIC, JFFS2_NODETYPE_XATTR, totlen)
    hdr_crc = _jcrc(hdr)
    body = struct.pack(">IIBBHI", xid, ver, xprefix, len(xname), len(value), _jcrc(payload))
    prefix = hdr + struct.pack(">I", hdr_crc) + body
    node_crc = _jcrc(prefix)
    raw = prefix + struct.pack(">I", node_crc) + payload
    return raw + b"\xff" * (totlen - len(raw))


def _pack_xref_node(ino: int, xid: int, xseqno: int) -> bytes:
    hdr = struct.pack(">HHI", JFFS2_MAGIC, JFFS2_NODETYPE_XREF, 28)
    hdr_crc = _jcrc(hdr)
    prefix = hdr + struct.pack(">IIII", hdr_crc, ino, xid, xseqno)
    return prefix + struct.pack(">I", _jcrc(prefix))


def _zlib_compress_page(chunk: bytes) -> tuple[int, bytes]:
    comp = zlib.compressobj(level=9)
    packed = comp.compress(chunk) + comp.flush()
    if len(packed) < len(chunk):
        return JFFS2_COMPR_ZLIB, packed
    return JFFS2_COMPR_NONE, chunk


def write_jffs2(
    tree: Jffs2Tree,
    eraseblock_size: int = ERASEBLOCK_SIZE,
    max_bytes: int = LAYOUT_R_MTD4_BYTES,
) -> tuple[bytes, dict]:
    """Emit a deterministic big-endian JFFS2 image without summary nodes."""
    blocks: list[bytearray] = []
    cur = bytearray(JFFS2_CLEANMARKER)
    live_bytes = 0

    def _emit(node: bytes) -> None:
        nonlocal cur, live_bytes
        if len(node) > eraseblock_size - len(JFFS2_CLEANMARKER):
            raise MigratedMtd4Error(f"JFFS2 node ({len(node)} B) exceeds eraseblock capacity")
        if len(cur) + len(node) > eraseblock_size:
            cur.extend(b"\xff" * (eraseblock_size - len(cur)))
            blocks.append(cur)
            cur = bytearray(JFFS2_CLEANMARKER)
        cur.extend(node)
        live_bytes += len(node)

    # Canonical traversal order assigns deterministic inode numbers, versions, xids.
    src_to_dst: dict[int, int] = {1: 1}
    next_ino = 2
    ordered_inos: list[int] = [1]
    dir_edges: list[tuple[int, bytes, int, int]] = []
    seen_dirs: set[int] = set()

    def _collect(src_ino: int) -> None:
        nonlocal next_ino
        if src_ino in seen_dirs:
            raise MigratedMtd4Error("directory cycle while writing JFFS2")
        seen_dirs.add(src_ino)
        dst_pino = src_to_dst[src_ino]
        for name in sorted(tree.children.get(src_ino, {})):
            c_src = tree.children[src_ino][name]
            c_inode = tree.inodes[c_src]
            if c_src not in src_to_dst:
                src_to_dst[c_src] = next_ino
                next_ino += 1
                ordered_inos.append(c_src)
            dst_cino = src_to_dst[c_src]
            dtype = DT_BY_IFMT.get(stat.S_IFMT(c_inode.mode), 0)
            dir_edges.append((dst_pino, name, dst_cino, dtype))
            if stat.S_ISDIR(c_inode.mode):
                _collect(c_src)
        seen_dirs.discard(src_ino)

    _collect(1)

    for src_ino in ordered_inos:
        dst_ino = src_to_dst[src_ino]
        inode = tree.inodes[src_ino]
        fmt = stat.S_IFMT(inode.mode)
        if fmt == stat.S_IFREG:
            if not inode.data:
                _emit(_pack_inode_node(
                    dst_ino, 1, inode, isize=0, offset=0, dsize=0,
                    compr=JFFS2_COMPR_NONE, cdata=b""))
            else:
                ver = 1
                for off in range(0, len(inode.data), PAGE_SIZE):
                    chunk = inode.data[off:off + PAGE_SIZE]
                    compr, cdata = _zlib_compress_page(chunk)
                    _emit(_pack_inode_node(
                        dst_ino, ver, inode, isize=len(inode.data), offset=off,
                        dsize=len(chunk), compr=compr, cdata=cdata))
                    ver += 1
        elif fmt == stat.S_IFLNK:
            _emit(_pack_inode_node(
                dst_ino, 1, inode, isize=len(inode.data), offset=0,
                dsize=len(inode.data), compr=JFFS2_COMPR_NONE, cdata=inode.data))
        elif fmt in (stat.S_IFCHR, stat.S_IFBLK):
            dev_bytes = _encode_dev(*inode.rdev)
            _emit(_pack_inode_node(
                dst_ino, 1, inode, isize=0, offset=0,
                dsize=len(dev_bytes), compr=JFFS2_COMPR_NONE, cdata=dev_bytes))
        else:
            _emit(_pack_inode_node(
                dst_ino, 1, inode, isize=0, offset=0, dsize=0,
                compr=JFFS2_COMPR_NONE, cdata=b""))

    dir_ver: dict[int, int] = {}
    for pino, name, ino, dtype in dir_edges:
        ver = dir_ver.get(pino, 0) + 1
        dir_ver[pino] = ver
        _emit(_pack_dirent_node(pino, ver, ino, name, dtype, SOURCE_DATE_EPOCH))

    # Deduplicated XATTR datums + XREFs with even xseqno starting at 2.
    datum_to_xid: dict[tuple[int, bytes, bytes], int] = {}
    xrefs: list[tuple[int, int]] = []
    next_xid = 1
    for src_ino in ordered_inos:
        dst_ino = src_to_dst[src_ino]
        inode = tree.inodes[src_ino]
        for (xprefix, xname), val in sorted(inode.xattrs.items()):
            key = (xprefix, xname, val)
            xid = datum_to_xid.get(key)
            if xid is None:
                xid = next_xid
                next_xid += 1
                datum_to_xid[key] = xid
                _emit(_pack_xattr_node(xid, 1, xprefix, xname, val))
            xrefs.append((dst_ino, xid))

    xseqno = 2
    for dst_ino, xid in xrefs:
        _emit(_pack_xref_node(dst_ino, xid, xseqno))
        xseqno += 2

    last_used = len(cur)
    cur.extend(b"\xff" * (eraseblock_size - len(cur)))
    blocks.append(cur)
    image = b"".join(blocks)
    if len(image) > max_bytes:
        raise MigratedMtd4Error(
            f"migrated mtd4 image is {len(image)} bytes, over the Layout R limit "
            f"of {max_bytes} bytes; refusing before writing output")

    eb_consumed = (len(blocks) - 1) * eraseblock_size + last_used
    total_kib = max_bytes // 1024
    used_kib = (eb_consumed + GC_RESERVE_BLOCKS * eraseblock_size + 1023) // 1024
    stats = {
        "eraseblocks": len(blocks),
        "imageBytes": len(image),
        "liveNodeBytes": live_bytes,
        "ebConsumedBytes": eb_consumed,
        "estimatedUsedKiB": used_kib,
        "estimatedFreeKiB": total_kib - used_kib,
    }
    return image, stats


# --------------------------------------------------------------------------
# Step 0 backup verification (offline, read-only)
# --------------------------------------------------------------------------

def _hash_file(path: Path) -> tuple[int, str, str]:
    sha = hashlib.sha256()
    md5 = hashlib.md5()
    total = 0
    with path.open("rb") as fh:
        for chunk in iter(lambda: fh.read(65536), b""):
            total += len(chunk)
            sha.update(chunk)
            md5.update(chunk)
    return total, sha.hexdigest(), md5.hexdigest()


def _parse_checksum_file(path: Path, digest_len: int) -> dict[str, str]:
    if path.is_symlink() or not path.is_file():
        raise MigratedMtd4Error(f"{path.name} is missing or not a regular file")
    pat = re.compile(rf"^([0-9a-f]{{{digest_len}}})  (\S+)$")
    out: dict[str, str] = {}
    for line in path.read_text(encoding="utf-8").splitlines():
        if not line.strip():
            continue
        m = pat.match(line)
        if not m or m.group(2) in out:
            raise MigratedMtd4Error(f"malformed or duplicate entry in {path.name}")
        out[m.group(2)] = m.group(1)
    return out


def _parse_remote_digest(path: Path, alg: str, expected_target: str) -> str:
    if path.is_symlink() or not path.is_file():
        raise MigratedMtd4Error(f"{path.name} is missing or not a regular file")
    digest_len = 64 if alg == "sha256" else 32
    lines = [ln.strip() for ln in path.read_text(encoding="utf-8").splitlines() if ln.strip()]
    if len(lines) != 1:
        raise MigratedMtd4Error(f"{path.name} must contain exactly one digest line")
    m = re.match(rf"^([0-9a-f]{{{digest_len}}})\s+(.+)$", lines[0])
    if not m:
        raise MigratedMtd4Error(f"{path.name} contains an invalid {alg} digest")
    target = m.group(2).strip()
    if target != expected_target and target != "-":
        raise MigratedMtd4Error(f"{path.name} target mismatch: {target!r}")
    return m.group(1)


def _check_no_symlinks_under(backup_dir: Path) -> None:
    if backup_dir.is_symlink() or not backup_dir.is_dir():
        raise MigratedMtd4Error(f"backup folder is missing or is a symlink: {backup_dir}")
    for root, dirs, files in os.walk(backup_dir, followlinks=False):
        root_path = Path(root)
        for name in dirs + files:
            if (root_path / name).is_symlink():
                raise MigratedMtd4Error(f"refusing backup containing symlink: {name}")


def _read_data_backup_tar(tar_path: Path) -> dict[str, tuple[int, str]]:
    """Validate ustar archive strictly and index regular files under data/."""
    size = tar_path.stat().st_size
    if size == 0 or size % 512 != 0:
        raise MigratedMtd4Error("data-backup.tar is empty or not 512-byte aligned")
    with tar_path.open("rb") as fh:
        pos = 0
        count = 0
        saw_end = False
        while pos < size:
            hdr = fh.read(512)
            if len(hdr) != 512:
                raise MigratedMtd4Error("data-backup.tar is truncated")
            if hdr == b"\x00" * 512:
                nxt = fh.read(512)
                if nxt != b"\x00" * 512:
                    raise MigratedMtd4Error("data-backup.tar has incomplete end marker")
                rest = fh.read()
                if any(rest):
                    raise MigratedMtd4Error("data-backup.tar has trailing non-zero bytes")
                saw_end = True
                break
            if hdr[257:262] != b"ustar" or hdr[262] not in (0, 0x20):
                raise MigratedMtd4Error("data-backup.tar is not a ustar archive")
            raw_crc = hdr[148:156].rstrip(b"\x00 ").lstrip(b" ")
            try:
                stored_crc = int(raw_crc, 8)
                raw_size = hdr[124:136].rstrip(b"\x00 ").lstrip(b" ")
                msize = int(raw_size, 8) if raw_size else 0
            except ValueError as exc:
                raise MigratedMtd4Error("data-backup.tar has invalid octal field") from exc
            s_u = sum(0x20 if 148 <= i < 156 else b for i, b in enumerate(hdr))
            s_s = sum(0x20 if 148 <= i < 156 else (b - 256 if b > 127 else b) for i, b in enumerate(hdr))
            if stored_crc not in (s_u, s_s):
                raise MigratedMtd4Error("data-backup.tar header checksum mismatch")
            padded = (msize + 511) & ~511
            if pos + 512 + padded > size:
                raise MigratedMtd4Error("data-backup.tar member payload is truncated")
            fh.seek(padded, os.SEEK_CUR)
            pos += 512 + padded
            count += 1
        if not saw_end or count == 0:
            raise MigratedMtd4Error("data-backup.tar is empty or missing end marker")

    entries: dict[str, tuple[int, str]] = {}
    with tarfile.open(tar_path, "r:") as tf:
        for member in tf.getmembers():
            if not member.isfile():
                continue
            rel = member.name
            while rel.startswith("./"):
                rel = rel[2:]
            rel = posixpath.normpath(rel) if rel else ""
            if not rel or rel == "." or rel.startswith("/") or rel.startswith(".."):
                continue
            fobj = tf.extractfile(member)
            if fobj is None:
                continue
            sha = hashlib.sha256()
            nbytes = 0
            for chunk in iter(lambda: fobj.read(65536), b""):
                nbytes += len(chunk)
                sha.update(chunk)
            entries[f"data/{rel}"] = (nbytes, sha.hexdigest())
    return entries


def _verify_step0_backup(backup_dir: Path, allow_unknown_stock_hashes: bool) -> dict:
    _check_no_symlinks_under(backup_dir)
    manifest_path = backup_dir / "manifest.json"
    if not manifest_path.is_file():
        raise MigratedMtd4Error("backup is missing manifest.json")
    try:
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        raise MigratedMtd4Error(f"cannot read manifest.json: {exc}") from exc

    if not isinstance(manifest, dict) or manifest.get("schemaVersion") != 1 or isinstance(manifest.get("schemaVersion"), bool):
        raise MigratedMtd4Error("unsupported backup manifest schemaVersion")
    if manifest.get("captureVerified") is not True:
        raise MigratedMtd4Error("backup manifest does not report captureVerified=true")
    if "atomicSnapshot" not in manifest or not isinstance(manifest.get("atomicSnapshot"), bool):
        raise MigratedMtd4Error("backup manifest is missing boolean atomicSnapshot field")

    starting_state = manifest.get("startingState")
    if starting_state not in ("stock-2.6.31", "two-slot-6.18"):
        raise MigratedMtd4Error(f"unsupported backup startingState: {starting_state!r}")

    preflight = manifest.get("preflight")
    if not isinstance(preflight, dict) or preflight.get("partitions", {}).get("matchesStock") is not True:
        raise MigratedMtd4Error("backup manifest does not confirm exact stock partition map")

    expected_files = [p[2] for p in STOCK_PARTITIONS] + ["data-backup.tar"]
    sha_sums = _parse_checksum_file(backup_dir / "SHA256SUMS.txt", 64)
    md5_sums = _parse_checksum_file(backup_dir / "MD5_LOCAL.txt", 32)
    if set(sha_sums) != set(expected_files) or set(md5_sums) != set(expected_files):
        raise MigratedMtd4Error("checksum files must cover exactly mtd0.bin..mtd6.bin and data-backup.tar")

    parts_list = manifest.get("partitions")
    if not isinstance(parts_list, list):
        raise MigratedMtd4Error("backup manifest is missing partitions list")
    parts_by_file = {p.get("file"): p for p in parts_list if isinstance(p, dict)}

    actual_sha256: dict[str, str] = {}
    for _idx, dev, fname, _off, expected_size, _name in STOCK_PARTITIONS:
        rec = parts_by_file.get(fname)
        if not rec or rec.get("verified") is not True:
            raise MigratedMtd4Error(f"backup manifest entry for {fname} is missing or unverified")
        fpath = backup_dir / fname
        if fpath.is_symlink() or not fpath.is_file():
            raise MigratedMtd4Error(f"backup file {fname} is missing or not a regular file")
        fsize, fsha, fmd5 = _hash_file(fpath)
        if fsize != expected_size:
            raise MigratedMtd4Error(f"{fname} size {fsize} does not match expected {expected_size}")
        if fsha != rec.get("localSha256") or fmd5 != rec.get("localMd5"):
            raise MigratedMtd4Error(f"{fname} checksum does not match manifest.json")
        if sha_sums.get(fname) != fsha or md5_sums.get(fname) != fmd5:
            raise MigratedMtd4Error(f"{fname} checksum does not match SHA256SUMS.txt/MD5_LOCAL.txt")
        alg = rec.get("remoteAlgorithm")
        if alg not in ("sha256", "md5"):
            raise MigratedMtd4Error(f"{fname} lacks a valid remoteAlgorithm")
        dev_read = rec.get("deviceRead")
        if not isinstance(dev_read, str) or not SAFE_MTD_DEV_RE.match(dev_read):
            raise MigratedMtd4Error(f"{fname} has invalid deviceRead path")
        remote_val = _parse_remote_digest(backup_dir / f"{dev}.remote-{alg}.txt", alg, dev_read)
        local_val = fsha if alg == "sha256" else fmd5
        if remote_val != rec.get("remoteBefore") or remote_val != rec.get("remoteAfter") or remote_val != local_val:
            raise MigratedMtd4Error(f"{fname} remote digest does not match local copy")
        if dev == "mtd4" and remote_val != rec.get("remoteAfterData"):
            raise MigratedMtd4Error("mtd4.bin remoteAfterData digest mismatch (changed during capture)")
        actual_sha256[fname] = fsha

    data_rec = manifest.get("dataBackup")
    data_path = backup_dir / "data-backup.tar"
    if not isinstance(data_rec, dict) or data_rec.get("verified") is not True or data_rec.get("remoteTarExit") != 0:
        raise MigratedMtd4Error("backup manifest entry for data-backup.tar is missing or unverified")
    if data_path.is_symlink() or not data_path.is_file():
        raise MigratedMtd4Error("data-backup.tar is missing or not a regular file")
    tsize, tsha, tmd5 = _hash_file(data_path)
    if tsize != data_rec.get("bytes") or tsha != data_rec.get("localSha256") or tmd5 != data_rec.get("localMd5"):
        raise MigratedMtd4Error("data-backup.tar does not match manifest.json")
    if sha_sums.get("data-backup.tar") != tsha or md5_sums.get("data-backup.tar") != tmd5:
        raise MigratedMtd4Error("data-backup.tar checksum does not match SHA256SUMS.txt/MD5_LOCAL.txt")
    talg = data_rec.get("remoteAlgorithm")
    if talg not in ("sha256", "md5"):
        raise MigratedMtd4Error("data-backup.tar lacks a valid remoteAlgorithm")
    trval = _parse_remote_digest(backup_dir / f"data-backup.remote-{talg}.txt", talg, "-")
    tlocal = tsha if talg == "sha256" else tmd5
    if trval != data_rec.get("remoteHash") or trval != tlocal:
        raise MigratedMtd4Error("data-backup.tar remote digest mismatch")

    if not allow_unknown_stock_hashes:
        if actual_sha256["mtd0.bin"] not in KNOWN_MTD0_SHA256:
            raise MigratedMtd4Error("mtd0.bin SHA-256 is not in the verified stock list")
        if actual_sha256["mtd3.bin"] not in KNOWN_MTD3_SHA256:
            raise MigratedMtd4Error("mtd3.bin SHA-256 is not verified 4.15.600 stock root")
        kh = manifest.get("knownHashes") or {}
        if kh.get("mtd0", {}).get("status") != "known" or kh.get("mtd3", {}).get("status") != "known-4.15.600":
            raise MigratedMtd4Error("manifest knownHashes does not confirm known stock mtd0/mtd3")

    tar_index = _read_data_backup_tar(data_path)
    return {
        "startingState": starting_state,
        "atomicSnapshot": manifest["atomicSnapshot"],
        "mtd3Sha256": actual_sha256["mtd3.bin"],
        "mtd4Sha256": actual_sha256["mtd4.bin"],
        "tarIndex": tar_index,
    }


# --------------------------------------------------------------------------
# Payload loading (dynamic from HUB_FILES / melodious-update.json)
# --------------------------------------------------------------------------

def _load_hub_files_from_release_py(release_py: Path) -> dict[str, tuple[str, str]]:
    mod = ast.parse(release_py.read_text(encoding="utf-8"), filename=str(release_py))
    for node in mod.body:
        if isinstance(node, ast.Assign):
            for tgt in node.targets:
                if isinstance(tgt, ast.Name) and tgt.id == "HUB_FILES":
                    raw = ast.literal_eval(node.value)
                    return {k: (v[0], str(v[1])) for k, v in raw.items()}
    raise MigratedMtd4Error(f"HUB_FILES not found in {release_py}")


def _load_payload(payload_dir: Path, dropbear_path: Path, dropbear_pin_path: Path | None) -> tuple[list[tuple[str, int, bytes]], bytes, str]:
    if payload_dir.is_symlink() or not payload_dir.is_dir():
        raise MigratedMtd4Error(f"payload directory not found: {payload_dir}")
    payload_root = payload_dir / "payload"
    if not payload_root.is_dir():
        raise MigratedMtd4Error(f"payload directory is missing payload/: {payload_dir}")
    for mpk in sorted(payload_root.rglob("*.mpk")):
        raise MigratedMtd4Error(f"refusing bundled plugin package in payload input: {mpk.name}")

    if dropbear_path.is_symlink() or not dropbear_path.is_file():
        raise MigratedMtd4Error(f"dropbearmulti asset not found: {dropbear_path}")
    dropbear_bytes = dropbear_path.read_bytes()
    if dropbear_pin_path is not None:
        if dropbear_pin_path.is_symlink() or not dropbear_pin_path.is_file():
            raise MigratedMtd4Error(f"dropbearmulti pin file not found: {dropbear_pin_path}")
        pin_text = dropbear_pin_path.read_text(encoding="utf-8")
        sha_m = re.search(r"^SHA256=([0-9a-f]{64})$", pin_text, re.M)
        size_m = re.search(r"^SIZE=(\d+)$", pin_text, re.M)
        if not sha_m or not size_m:
            raise MigratedMtd4Error(f"invalid dropbearmulti pin file: {dropbear_pin_path}")
        if len(dropbear_bytes) != int(size_m.group(1)) or _sha256(dropbear_bytes) != sha_m.group(1):
            raise MigratedMtd4Error("dropbearmulti does not match build/pins/dropbearmulti")

    manifest_path = payload_dir / "melodious-update.json"
    expected_hashes: dict[str, tuple[int, str]] = {}
    payload_version = "dev"
    if manifest_path.is_file():
        if manifest_path.is_symlink():
            raise MigratedMtd4Error("melodious-update.json must not be a symlink")
        try:
            upd = json.loads(manifest_path.read_text(encoding="utf-8"))
        except (OSError, json.JSONDecodeError) as exc:
            raise MigratedMtd4Error(f"invalid melodious-update.json: {exc}") from exc
        payload_version = str(upd.get("version") or "dev")
        hub_files: dict[str, tuple[str, str]] = {}
        for item in upd.get("hub", {}).get("files", []):
            rel = item["path"]
            hub_files[rel] = (item["dest"], str(item["mode"]))
            expected_hashes[rel] = (int(item["size"]), str(item["sha256"]))
        if not hub_files:
            raise MigratedMtd4Error("melodious-update.json contains no hub.files entries")
    else:
        rel_py = payload_dir / "tools" / "releases" / "release.py"
        if not rel_py.is_file():
            rel_py = REPO_ROOT / "tools" / "releases" / "release.py"
        if not rel_py.is_file():
            raise MigratedMtd4Error("cannot derive HUB_FILES (no melodious-update.json or release.py)")
        hub_files = _load_hub_files_from_release_py(rel_py)

    bin_md5: dict[str, str] = {}
    bin_manifest = payload_root / "bin" / "MANIFEST.txt"
    if bin_manifest.is_file() and not bin_manifest.is_symlink():
        for line in bin_manifest.read_text(encoding="utf-8", errors="replace").splitlines():
            m = re.match(r"^([0-9a-f]{32})\s+(\S+)$", line)
            if m:
                bin_md5[f"payload/bin/{m.group(2)}"] = m.group(1)

    installed: list[tuple[str, int, bytes]] = []
    for rel in sorted(hub_files):
        if rel.startswith("payload/modules/usb-net/"):
            continue
        if rel == "payload/bin/dropbearmulti":
            raise MigratedMtd4Error("dropbearmulti must be supplied separately, never via HUB_FILES")
        dest, mode_str = hub_files[rel]
        src_path = payload_dir / rel
        if src_path.is_symlink() or not src_path.is_file():
            raise MigratedMtd4Error(f"missing or unsafe payload file: {rel}")
        raw = src_path.read_bytes()
        if rel in expected_hashes:
            esize, esha = expected_hashes[rel]
            if len(raw) != esize or _sha256(raw) != esha:
                raise MigratedMtd4Error(f"payload file {rel} failed melodious-update.json verification")
        if rel in bin_md5 and _md5(raw) != bin_md5[rel]:
            raise MigratedMtd4Error(f"payload file {rel} failed payload/bin/MANIFEST.txt verification")
        installed.append((dest.lstrip("/"), int(mode_str, 8), raw))
    return installed, dropbear_bytes, payload_version


# --------------------------------------------------------------------------
# D27 selection rules and legacy TV offline preservation
# --------------------------------------------------------------------------

def _cap_breadcrumb(data: bytes, max_bytes: int = BREADCRUMB_MAX_BYTES) -> bytes:
    if len(data) <= max_bytes:
        return data
    lines = data.splitlines(keepends=True)
    kept: list[bytes] = []
    total = 0
    for line in reversed(lines):
        if total + len(line) > max_bytes:
            break
        kept.append(line)
        total += len(line)
    kept.reverse()
    return b"".join(kept)


def _norm_children_map(entries: dict[str, tuple[int, Jffs2Inode]]) -> dict[str, list[str]]:
    by_parent: dict[str, list[str]] = {}
    for p in entries:
        parent = posixpath.dirname(p)
        by_parent.setdefault(parent if parent != "." else "", []).append(posixpath.basename(p))
    return by_parent


def _legacy_tv_status(entries: dict[str, tuple[int, Jffs2Inode]]) -> dict[str, bool]:
    """Return {webos: keep_bool, androidtv: keep_bool} matching bundled_plugins.sh."""
    by_parent = _norm_children_map(entries)

    def _is_reg(path: str) -> bool:
        item = entries.get(path)
        return item is not None and stat.S_ISREG(item[1].mode)

    def _has_direct_reg(dirpath: str) -> bool:
        return any(
            _is_reg(f"{dirpath}/{name}" if dirpath else name)
            for name in by_parent.get(dirpath, ())
        )

    def _installed(pid: str) -> bool:
        for name in by_parent.get("data/codex/plugins/registry", ()):
            rec_path = f"data/codex/plugins/registry/{name}"
            if not _is_reg(rec_path):
                continue
            text = entries[rec_path][1].data.decode("utf-8", "replace")
            for line in text.splitlines():
                parts = line.split()
                if len(parts) >= 2 and parts[0] == pid and parts[1].isdigit() and int(parts[1]) > 0:
                    if _is_reg(f"data/codex/plugins/slots/{pid}/{parts[1]}/manifest.json"):
                        return True
        return False

    dev_list = entries.get("data/resources/DeviceList.json")
    dev_bytes = dev_list[1].data if (dev_list is not None and stat.S_ISREG(dev_list[1].mode)) else b""

    def _needed(pid: str) -> bool:
        if pid == "com.melodious.webos":
            if _is_reg("data/codex/webos/tvs.tsv"):
                return True
            tag = b"melodious-webos-"
        else:
            if _has_direct_reg("data/codex/androidtv"):
                return True
            tag = b"melodious-androidtv-"
        if _has_direct_reg(f"data/codex/plugins/state/{pid}") or _has_direct_reg(f"data/codex/plugins/state/{pid}/vault"):
            return True
        return tag in dev_bytes

    out: dict[str, bool] = {}
    for short, (pid, _paths) in LEGACY_TV_DAEMONS.items():
        out[short] = (not _installed(pid)) and _needed(pid)
    return out


def _is_volatile_data_path(rel: str) -> bool:
    if not rel.startswith("data/"):
        return True
    if rel == "data/codex/last-boot.log":
        return True
    if rel.startswith("data/codex/resource-backups/") or rel.startswith("data/codex-backups/"):
        return True
    if fnmatch.fnmatch(posixpath.basename(rel), "*.log*"):
        return True
    return False


def _reported_hub_id(preferences: bytes) -> str | None:
    """The hub's own ID, or None. Logitech's engine refuses every other one, so it is never guessed."""
    try:
        value = json.loads(preferences.decode("utf-8")).get("remoteId")
    except (ValueError, AttributeError):
        return None
    text = str(value) if type(value) in (int, str) else ""
    return text if re.fullmatch(r"[1-9][0-9]{3,}", text) else None


def _filter_and_assemble(
    src_tree: Jffs2Tree,
    tar_index: dict[str, tuple[int, str]],
    payload_files: list[tuple[str, int, bytes]],
    dropbear_bytes: bytes,
) -> tuple[Jffs2Tree, dict]:
    root_children = src_tree.children.get(1, {})
    has_upper = b"upper" in root_children
    if has_upper:
        if not stat.S_ISDIR(src_tree.inodes[root_children[b"upper"]].mode):
            raise MigratedMtd4Error("mtd4.bin 'upper' entry is not a directory")
        unexpected = sorted(
            name.decode("utf-8", "surrogateescape")
            for name in root_children
            if name != b"upper" and name not in CONTROL_ROOT_ENTRIES
        )
        if unexpected:
            raise MigratedMtd4Error(
                f"refusing mixed flat and upper/ layout in mtd4.bin: {unexpected[:5]}")
        start_ino = root_children[b"upper"]
    else:
        start_ino = 1

    # Collect normalized source entries (excluding control roots in flat layout).
    src_entries: dict[str, tuple[int, Jffs2Inode]] = {}
    for rel, ino, inode in src_tree.walk(start_ino=start_ino):
        top = rel.split("/", 1)[0].encode("utf-8", "surrogateescape")
        if not has_upper and top in CONTROL_ROOT_ENTRIES:
            continue
        src_entries[rel] = (ino, inode)

    legacy_keep = _legacy_tv_status(src_entries)
    legacy_drop_paths: set[str] = set()
    for short, (_pid, paths) in LEGACY_TV_DAEMONS.items():
        if not legacy_keep[short]:
            legacy_drop_paths.update(paths)

    payload_dests = {dest for dest, _mode, _data in payload_files}
    payload_dests.add("data/codex/bin/dropbearmulti")
    payload_dests.add("data/codex/bin/dropbear")
    payload_dests.add("data/codex/bin/dropbearkey")

    # Newest-1 backup generations (rule 4a/4b/4c).
    rb_prefix = "data/codex/resource-backups/"
    cb_prefix = "data/codex-backups/"
    full_rb = sorted(
        p[len(rb_prefix):] for p in src_entries
        if p.startswith(rb_prefix) and "/" not in p[len(rb_prefix):]
        and FULL_BACKUP_RE.match(p[len(rb_prefix):])
    )
    settings_rb = sorted(
        p[len(rb_prefix):] for p in src_entries
        if p.startswith(rb_prefix) and "/" not in p[len(rb_prefix):]
        and SETTINGS_BACKUP_RE.match(p[len(rb_prefix):])
    )
    handoffs = sorted(
        p[len(cb_prefix):] for p in src_entries
        if p.startswith(cb_prefix) and "/" not in p[len(cb_prefix):]
        and HANDOFF_RE.match(p[len(cb_prefix):])
    )
    keep_full_rb = full_rb[-1] if full_rb else None
    keep_settings_rb = settings_rb[-1] if settings_rb else None
    keep_handoff = handoffs[-1] if handoffs else None

    def _drop_category(rel: str) -> str | None:
        if rel in payload_dests:
            return "e"
        if rel in DROP_EXACT_A:
            return "a"
        if rel == "data/codex/modules" or rel.startswith("data/codex/modules/"):
            return "a"
        if CODEXSSH_STAGE_RE.match(rel) or CODEXSSH_KEYCHECK_RE.match(rel) or PKG_CODEXSSH_RE.match(rel):
            return "a"
        if rel == "data/rootssh" or rel.startswith("data/rootssh/"):
            return "a"
        if rel == "cache" or rel.startswith("cache/"):
            return "a"
        if rel in legacy_drop_paths:
            return "a"
        if BUNDLED_STAMP_RE.match(rel):
            return "a"
        if rel.startswith(rb_prefix):
            top = rel[len(rb_prefix):].split("/", 1)[0]
            if FULL_BACKUP_RE.match(top) and top != keep_full_rb:
                return "b"
            if SETTINGS_BACKUP_RE.match(top) and top != keep_settings_rb:
                return "b"
        if rel.startswith(cb_prefix):
            top = rel[len(cb_prefix):].split("/", 1)[0]
            if not (HANDOFF_RE.match(top) and top == keep_handoff):
                return "b"
        if PASSWD_BAK_RE.match(rel):
            return "b"
        if rel in ("data/codex/ir-events.log", "data/codex/ir-events.log.1"):
            return "c"
        return None

    dropped_stats = {cat: {"count": 0, "rawBytes": 0} for cat in ("a", "b", "c", "e")}
    opaque_parents: set[str] = set()
    whiteouts: list[tuple[str, bytes]] = []  # (parent_rel, target_name_bytes)
    kept: dict[str, tuple[int, Jffs2Inode]] = {}

    for rel in sorted(src_entries):
        ino, inode = src_entries[rel]
        base = posixpath.basename(rel)
        parent = posixpath.dirname(rel)
        parent = "" if parent == "." else parent

        # Handle unionfs whiteouts (rule 3e) before regular keep/drop.
        if base == ".wh.__dir_opaque":
            if parent and _drop_category(parent) is not None:
                dropped_stats["a"]["count"] += 1
                dropped_stats["a"]["rawBytes"] += len(inode.data)
            else:
                opaque_parents.add(parent)
                dropped_stats["a"]["count"] += 1
            continue
        if base.startswith(".wh.") and base != ".wh." and base not in (".wh..", ".wh..."):
            target = base[4:]
            if target.startswith(".wh."):
                dropped_stats["a"]["count"] += 1
                continue
            if parent and _drop_category(parent) is not None:
                dropped_stats["a"]["count"] += 1
                continue
            sibling = f"{parent}/{target}" if parent else target
            sib_entry = src_entries.get(sibling)
            if sib_entry is not None:
                sib_inode = sib_entry[1]
                if not (stat.S_ISCHR(sib_inode.mode) and sib_inode.rdev == (0, 0)):
                    raise MigratedMtd4Error(f"whiteout conflicts with live sibling: {sibling}")
            whiteouts.append((parent, target.encode("utf-8", "surrogateescape")))
            dropped_stats["a"]["count"] += 1
            continue

        cat = _drop_category(rel)
        if cat is not None:
            dropped_stats[cat]["count"] += 1
            dropped_stats[cat]["rawBytes"] += len(inode.data) if stat.S_ISREG(inode.mode) else 0
            continue
        kept[rel] = (ino, inode)

    # Drop empty container dirs left behind by D27 (bundled/, resource-backups/, codex-backups/).
    for container in ("data/codex/plugins/bundled", "data/codex/resource-backups", "data/codex-backups"):
        if container in kept and not any(k.startswith(container + "/") for k in kept):
            del kept[container]
            opaque_parents.discard(container)

    # Validate kept critical JSONs, non-volatile data-backup.tar cross-check,
    # authorized_keys safety, and no dangling symlink targeting /data/rootssh.
    for jpath in CRITICAL_RESOURCE_JSONS:
        item = kept.get(jpath)
        if item is not None and stat.S_ISREG(item[1].mode) and item[1].data:
            try:
                json.loads(item[1].data.decode("utf-8"))
            except (UnicodeDecodeError, json.JSONDecodeError) as exc:
                raise MigratedMtd4Error(f"critical resource JSON is corrupt ({jpath}): {exc}") from exc

    for rel, (_ino, inode) in kept.items():
        if stat.S_ISREG(inode.mode) and not _is_volatile_data_path(rel) and rel in tar_index:
            tsize, tsha = tar_index[rel]
            if len(inode.data) != tsize or _sha256(inode.data) != tsha:
                raise MigratedMtd4Error(
                    f"data-backup.tar mismatch on {rel} (possible live write during Step 0 backup; "
                    "take a fresh backup while the hub is idle)")
        if stat.S_ISLNK(inode.mode):
            target = inode.data.decode("utf-8", "surrogateescape")
            norm_tgt = posixpath.normpath(
                target if target.startswith("/") else posixpath.join("/" + posixpath.dirname(rel), target)
            )
            if norm_tgt == "/data/rootssh" or norm_tgt.startswith("/data/rootssh/"):
                raise MigratedMtd4Error(f"kept symlink targets dropped /data/rootssh: {rel}")

    ak = kept.get("home/root/.ssh/authorized_keys")
    if ak is not None and stat.S_ISLNK(ak[1].mode):
        raise MigratedMtd4Error("authorized_keys must not be a symlink")
    authorized_keys_present = ak is not None and stat.S_ISREG(ak[1].mode) and len(ak[1].data) > 0

    # Assemble destination tree: strictly /upper/ (0755) + empty /work/ (0700).
    dst = Jffs2Tree()
    upper_ino = dst.ensure_dir("upper", 0o755)
    dst.ensure_dir("work", 0o700)

    src_ino_to_dst: dict[int, int] = {}
    for rel in sorted(kept):
        src_ino, inode = kept[rel]
        parent_rel = posixpath.dirname(rel)
        parent_rel = "" if parent_rel == "." else parent_rel
        pino = dst.ensure_dir(f"upper/{parent_rel}" if parent_rel else "upper")
        name = posixpath.basename(rel).encode("utf-8", "surrogateescape")

        if src_ino in src_ino_to_dst and not stat.S_ISDIR(inode.mode):
            dst.link(pino, name, src_ino_to_dst[src_ino])
            continue

        xattrs = {k: v for k, v in inode.xattrs.items() if k != XATTR_ORIGIN_KEY}
        data = inode.data
        mode = inode.mode
        if rel == "etc/usagelog" and stat.S_ISREG(mode):
            if data:
                dropped_stats["c"]["count"] += 1
                dropped_stats["c"]["rawBytes"] += len(data)
            data = b""
            mode = stat.S_IFREG | 0o644
        elif rel == "data/codex/last-boot.log" and stat.S_ISREG(mode) and len(data) > BREADCRUMB_MAX_BYTES:
            capped = _cap_breadcrumb(data, BREADCRUMB_MAX_BYTES)
            dropped_stats["c"]["count"] += 1
            dropped_stats["c"]["rawBytes"] += len(data) - len(capped)
            data = capped

        new_ino = dst.add_inode(
            mode, uid=inode.uid, gid=inode.gid,
            mtime=SOURCE_DATE_EPOCH, atime=SOURCE_DATE_EPOCH, ctime=SOURCE_DATE_EPOCH,
            data=data, rdev=inode.rdev, xattrs=xattrs,
        )
        src_ino_to_dst[src_ino] = new_ino
        dst.link(pino, name, new_ino)

    # Apply translated opaque directory markers (only on kept directories).
    for parent in sorted(opaque_parents):
        target_path = f"upper/{parent}" if parent else "upper"
        hit = dst.get(target_path)
        if hit is not None and stat.S_ISDIR(hit[1].mode):
            hit[1].xattrs[XATTR_OPAQUE_KEY] = b"y"

    # Emit translated 0:0 char device whiteouts.
    for parent, name in sorted(whiteouts):
        if parent and dst.get(f"upper/{parent}") is None:
            continue
        pino = dst.ensure_dir(f"upper/{parent}" if parent else "upper")
        if name in dst.children.get(pino, {}):
            continue
        w_ino = dst.add_inode(stat.S_IFCHR | 0, uid=0, gid=0, rdev=(0, 0))
        dst.link(pino, name, w_ino)

    # Install 3.0 payload wiring dirs, files, pinned dropbearmulti, symlinks, marker.
    for dir_rel, dmode in PAYLOAD_WIRING_DIRS:
        pino = dst.ensure_dir(f"upper/{dir_rel}", dmode)
        dst.inodes[pino].mode = stat.S_IFDIR | dmode

    for dest_rel, mode_bits, raw in payload_files:
        parent_rel = posixpath.dirname(dest_rel)
        pino = dst.ensure_dir(f"upper/{parent_rel}")
        f_ino = dst.add_inode(stat.S_IFREG | mode_bits, uid=0, gid=0, data=raw)
        dst.link(pino, posixpath.basename(dest_rel).encode("utf-8"), f_ino)

    bin_ino = dst.ensure_dir("upper/data/codex/bin", 0o755)
    db_ino = dst.add_inode(stat.S_IFREG | 0o755, uid=0, gid=0, data=dropbear_bytes)
    dst.link(bin_ino, b"dropbearmulti", db_ino)
    for link_name in (b"dropbear", b"dropbearkey"):
        lnk_ino = dst.add_inode(stat.S_IFLNK | 0o777, uid=0, gid=0, data=b"dropbearmulti")
        dst.link(bin_ino, link_name, lnk_ino)

    if dst.get("upper/data/codex/repair_remote_maps") is None:
        m_ino = dst.add_inode(stat.S_IFREG | 0o644, uid=0, gid=0, data=b"")
        dst.link(dst.ensure_dir("upper/data/codex"), b"repair_remote_maps", m_ino)

    def _missing(rel: str) -> bool:
        hit = dst.get(f"upper/{rel}")
        return hit is None or (stat.S_ISCHR(hit[1].mode) and hit[1].rdev == (0, 0))  # or a whiteout

    prefs = kept.get(PREFERENCES_PATH)
    hub_id = _reported_hub_id(prefs[1].data) if prefs is not None else None
    setup_files = list(SETUP_FILES)
    if hub_id:
        setup_files.append((HUB_ID_PATH, 0o644, f"{hub_id}\n".encode("ascii")))
    created: list[str] = []
    for rel, mode, raw in setup_files:
        if _missing(rel):
            s_ino = dst.add_inode(stat.S_IFREG | mode, uid=0, gid=0, data=raw)
            dst.link(dst.ensure_dir(f"upper/{posixpath.dirname(rel)}"), posixpath.basename(rel).encode("utf-8"), s_ino)
            created.append(rel)

    warnings = [] if authorized_keys_present else ["authorized_keys absent; recovery stays HTTP-only"]
    if _missing(HUB_ID_PATH):
        warnings.append("hub_id absent and no valid remoteId in the hub's preferences; "
                        "the web app can't use the engine until the ID is set")

    # Ensure root upper/ mode stays 0755 regardless of source root.
    dst.inodes[upper_ino].mode = stat.S_IFDIR | 0o755

    meta = {
        "legacyTvKept": legacy_keep,
        "keptNewest": {
            "resourceBackup": keep_full_rb,
            "settingsBackup": keep_settings_rb,
            "handoff": keep_handoff,
        },
        "droppedSummary": dropped_stats,
        "keptSourceEntries": len(kept),
        "authorizedKeysPresent": authorized_keys_present,
        "setupFilesCreated": created,
        "warnings": warnings,
    }
    return dst, meta


# --------------------------------------------------------------------------
# Top-level builder and CLI
# --------------------------------------------------------------------------

def build_migrated_mtd4(
    backup_dir,
    payload_dir,
    dropbear_path,
    out_path,
    *,
    dropbear_pin_path=DEFAULT_DROPBEAR_PIN,
    max_bytes: int = LAYOUT_R_MTD4_BYTES,
    floor_kib: int = DEFAULT_FLOOR_KIB,
    allow_unknown_stock_hashes: bool = False,
) -> dict:
    backup_path = Path(backup_dir)
    payload_path = Path(payload_dir)
    db_path = Path(dropbear_path)
    out = Path(out_path)
    pin_path = Path(dropbear_pin_path) if dropbear_pin_path is not None else None

    if backup_path.exists():
        real_bkp = os.path.realpath(backup_path)
        real_out = os.path.realpath(out)
        if real_out == real_bkp or real_out.startswith(real_bkp + os.sep):
            raise MigratedMtd4Error("output path must not reside inside the Step 0 backup folder")

    verified = _verify_step0_backup(backup_path, allow_unknown_stock_hashes)
    payload_files, dropbear_bytes, payload_version = _load_payload(payload_path, db_path, pin_path)

    mtd4_bytes = (backup_path / "mtd4.bin").read_bytes()
    src_tree = parse_jffs2(mtd4_bytes)
    dst_tree, meta = _filter_and_assemble(src_tree, verified["tarIndex"], payload_files, dropbear_bytes)

    def _write_migration_record(image_data_bytes: int, est_free_kib: int) -> None:
        rec = {
            "schemaVersion": 1,
            "fromStartingState": verified["startingState"],
            "sourceMtd4Sha256": verified["mtd4Sha256"],
            "sourceMtd3Sha256": verified["mtd3Sha256"],
            "builderVersion": BUILDER_VERSION,
            "payloadVersion": payload_version,
            "legacyTvKept": meta["legacyTvKept"],
            "keptNewest": meta["keptNewest"],
            "droppedSummary": meta["droppedSummary"],
            "floorKiB": floor_kib,
            "imageDataBytes": image_data_bytes,
            "estimatedFreeKiB": est_free_kib,
        }
        raw = (json.dumps(rec, indent=2, sort_keys=True) + "\n").encode("utf-8")
        parent = dst_tree.ensure_dir("upper/" + posixpath.dirname(MIGRATION_RECORD_PATH))
        existing = dst_tree.children[parent].get(b"layout-r-migration.json")
        if existing is not None:
            dst_tree.inodes[existing].data = raw
            dst_tree.inodes[existing].mode = stat.S_IFREG | 0o644
        else:
            r_ino = dst_tree.add_inode(stat.S_IFREG | 0o644, uid=0, gid=0, data=raw)
            dst_tree.link(parent, b"layout-r-migration.json", r_ino)

    _write_migration_record(0, 0)
    image, stats = write_jffs2(dst_tree, max_bytes=max_bytes)
    for _ in range(2):
        prev = (stats["ebConsumedBytes"], stats["estimatedFreeKiB"])
        _write_migration_record(stats["ebConsumedBytes"], stats["estimatedFreeKiB"])
        image, stats = write_jffs2(dst_tree, max_bytes=max_bytes)
        if (stats["ebConsumedBytes"], stats["estimatedFreeKiB"]) == prev:
            break

    if stats["estimatedFreeKiB"] < floor_kib:
        raise MigratedMtd4Error(
            f"estimated free space {stats['estimatedFreeKiB']} KiB is below the "
            f"{floor_kib} KiB Layout R mtd4 floor; refusing before writing output")

    back = parse_jffs2(image)
    if sorted(back.children.get(1, {})) != [b"upper", b"work"]:
        raise MigratedMtd4Error("round-trip verification failed: root must contain only /upper and /work")
    if back.children.get(back.children[1][b"work"], {}):
        raise MigratedMtd4Error("round-trip verification failed: /work is not empty")
    if tree_manifest(back) != tree_manifest(dst_tree):
        raise MigratedMtd4Error("round-trip verification failed: readback tree differs from built tree")

    sha = _sha256(image)
    report = {
        "schemaVersion": 1,
        "out": str(out),
        "sha256": sha,
        "size": len(image),
        "maxBytes": max_bytes,
        "floorKiB": floor_kib,
        "fromStartingState": verified["startingState"],
        "atomicSnapshot": verified["atomicSnapshot"],
        "sourceMtd3Sha256": verified["mtd3Sha256"],
        "sourceMtd4Sha256": verified["mtd4Sha256"],
        "builderVersion": BUILDER_VERSION,
        "payloadVersion": payload_version,
        "payloadFileCount": len(payload_files) + 1,
        "legacyTvKept": meta["legacyTvKept"],
        "keptNewest": meta["keptNewest"],
        "droppedSummary": meta["droppedSummary"],
        "keptSourceEntries": meta["keptSourceEntries"],
        "authorizedKeysPresent": meta["authorizedKeysPresent"],
        "setupFilesCreated": meta["setupFilesCreated"],
        "warnings": meta["warnings"],
        "imageStats": stats,
        "estimatedFreeKiB": stats["estimatedFreeKiB"],
        "freeSpaceNote": "Derived offline estimate only; authoritative pass requires QEMU/hub df -k.",
    }

    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_bytes(image)
    Path(f"{out}.sha256").write_text(sha + "\n", encoding="utf-8")
    Path(f"{out}.report.json").write_text(json.dumps(report, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    return report


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Build Layout R's migrated mtd4 JFFS2 image from a verified Step 0 backup.")
    parser.add_argument("--backup", required=True, help="verified Step 0 backup folder")
    parser.add_argument("--payload-dir", required=True, help="extracted hub release folder or repo root")
    parser.add_argument("--dropbear", required=True, help="path to pinned dropbearmulti binary")
    parser.add_argument("--out", required=True, help="output image path (must be outside --backup)")
    parser.add_argument("--dropbear-pin", default=str(DEFAULT_DROPBEAR_PIN),
                        help="dropbearmulti pin file")
    parser.add_argument("--max-bytes", type=int, default=LAYOUT_R_MTD4_BYTES)
    parser.add_argument("--floor-kib", type=int, default=DEFAULT_FLOOR_KIB)
    parser.add_argument("--skip-known-hash-check", action="store_true",
                        help="test-only flag for synthetic fixtures")
    args = parser.parse_args(argv)
    try:
        report = build_migrated_mtd4(
            args.backup,
            args.payload_dir,
            args.dropbear,
            args.out,
            dropbear_pin_path=args.dropbear_pin,
            max_bytes=args.max_bytes,
            floor_kib=args.floor_kib,
            allow_unknown_stock_hashes=args.skip_known_hash_check,
        )
    except MigratedMtd4Error as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1
    print(f"mtd4-layout-r.jffs2: {report['size']} bytes ({report['imageStats']['eraseblocks']} EBs), "
          f"est_free={report['estimatedFreeKiB']} KiB (floor {report['floorKiB']} KiB), "
          f"sha256={report['sha256']}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
