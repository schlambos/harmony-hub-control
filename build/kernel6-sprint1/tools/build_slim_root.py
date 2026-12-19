#!/usr/bin/env python3
"""Build Layout R's slim root (slim-root-extra.sqfs) locally on the owner's PC.

The slim root is the hub's own stock mtd3 root with Melodious's removals, the
BusyBox 1.37 swap and the slim-root-files/ overlay (the same edits
build-slim-root.sh makes). It contains Logitech's proprietary binaries, so it
is never published: the installer builds it from the owner's own backed-up
mtd3.bin, right after the backup is verified and before any flash write.

Pure Python standard library only (struct + lzma): no unsquashfs, no
mksquashfs, no POSIX shell, no host filesystem extraction. That matters
because stock mtd3 uses legacy OpenWrt LZMA1 compression (which standard
unsquashfs cannot read) and holds device nodes and symlinks that cannot be
unpacked onto Windows or a non-root macOS/Linux filesystem. Everything is
parsed, mutated, verified and packed in memory.

  build_slim_root.py --mtd3 <backup>/mtd3.bin --out <dir>/slim-root-extra.sqfs

Inputs beside the backup (all Melodious's own, from the hub release zip):
third_party/busybox-1.37.0/busybox + applets.txt, checked against
build/pins/busybox when the pin file is present, and the overlay in
build/kernel6-sprint1/slim-root-files/. No Logitech file is read from
anywhere but the owner's own mtd3.bin.
"""

from __future__ import annotations

import argparse
import hashlib
import lzma
import os
import posixpath
import struct
import sys
from pathlib import Path

BLOCK_SIZE = 256 * 1024
MAX_BYTES = 3_211_264  # Layout R mtd3: 3,136 KiB (49 erase blocks)
SOURCE_DATE_EPOCH = 1_796_428_800
METADATA_SIZE = 8192
NO_FRAGMENT = 0xFFFFFFFF
COMP_GZIP, COMP_LZMA_LEGACY, COMP_XZ = 1, 2, 4
REQUIRED_PATHS = (
    "/sbin/init", "/bin/busybox", "/bin/sh", "/etc/init.d/rcS",
    "/usr/bin/hal", "/usr/bin/netmonitor", "/usr/bin/watchdog",
    "/usr/sbin/bluetoothd", "/usr/sbin/bccmd", "/usr/sbin/hciattach",
    "/usr/sbin/hciconfig", "/usr/sbin/wpa_cli", "/usr/sbin",
    "/opt/luaworks/works/usbmgr.lua",
)
USBHID_TARGET = "/data/codex/bin/melodious-usbd"
MODULES_DIR = "/lib/modules/2.6.31-g89d565c"


class SlimRootError(Exception):
    """A plain, user-facing refusal: bad backup, wrong firmware, oversize."""


# --------------------------------------------------------------------------
# SquashFS reading (4.0; gzip, legacy LZMA1 and XZ metadata/data blocks)
# --------------------------------------------------------------------------

def _decompress_block(comp: int, raw: bytes, uncompressed: bool, expected: int) -> bytes:
    if uncompressed:
        return raw
    if comp == COMP_XZ:
        out = lzma.decompress(raw, format=lzma.FORMAT_XZ)
    elif comp == COMP_GZIP:
        import zlib

        out = zlib.decompress(raw)
    elif comp == COMP_LZMA_LEGACY:
        # Legacy LZMA1: 5-byte properties/dictionary header, then a raw
        # LZMA1 stream with no uncompressed-size field. Splice in the
        # unknown-size sentinel so stdlib lzma (FORMAT_ALONE) accepts it.
        if len(raw) < 5:
            raise SlimRootError("corrupt SquashFS: short LZMA block")
        # The hub's legacy stream has no size field (splice the sentinel
        # in); a stream that keeps its size field decodes as it is.
        out = None
        for payload in (raw[:5] + b"\xff" * 8 + raw[5:], raw):
            try:
                dec = lzma.LZMADecompressor(format=lzma.FORMAT_ALONE)
                out = dec.decompress(payload, expected + METADATA_SIZE)[:expected]
                break
            except lzma.LZMAError:
                continue
        if out is None:
            raise SlimRootError("corrupt SquashFS: LZMA block does not decode")
    else:
        raise SlimRootError(f"unsupported SquashFS compression id {comp}")
    if len(out) > expected:
        raise SlimRootError("corrupt SquashFS: block decompressed past its expected size")
    return out


def _read_metadata(data: bytes, comp: int, offset: int) -> tuple[bytes, int]:
    """One metadata block at a compressed file offset; (decompressed, next)."""
    if offset + 2 > len(data):
        raise SlimRootError("corrupt SquashFS: metadata block past end of image")
    (header,) = struct.unpack_from("<H", data, offset)
    size = header & 0x7FFF
    raw = data[offset + 2: offset + 2 + size]
    if len(raw) != size:
        raise SlimRootError("corrupt SquashFS: short metadata block")
    return _decompress_block(comp, raw, bool(header & 0x8000), METADATA_SIZE), offset + 2 + size


def _load_table(data: bytes, comp: int, start: int, end: int) -> tuple[bytes, dict[int, int]]:
    """Decompress a whole metadata table. Returns (bytes, map of compressed
    block offset relative to the table start -> decompressed offset)."""
    out = bytearray()
    block_map: dict[int, int] = {}
    offset = start
    while offset < end:
        block_map[offset - start] = len(out)
        block, offset = _read_metadata(data, comp, offset)
        out += block
    return bytes(out), block_map


class Node:
    __slots__ = ("kind", "mode", "uid", "gid", "mtime", "data", "target", "rdev", "children")

    def __init__(self, kind: str, mode: int = 0o755, mtime: int = SOURCE_DATE_EPOCH):
        self.kind = kind  # dir file symlink chrdev blkdev fifo socket
        self.mode = mode
        self.uid = 0
        self.gid = 0
        self.mtime = mtime
        self.data = b""          # file only
        self.target = ""         # symlink only
        self.rdev = 0            # chrdev/blkdev only
        self.children: dict[str, Node] = {}  # dir only

    def walk(self, path: str = ""):
        yield path or "/", self
        if self.kind == "dir":
            for name in sorted(self.children):
                yield from self.children[name].walk((path + "/" + name) if path else "/" + name)

    def get(self, path: str) -> "Node | None":
        node: Node = self
        for part in [p for p in path.split("/") if p]:
            if node.kind != "dir" or part not in node.children:
                return None
            node = node.children[part]
        return node

    def ensure_dir(self, path: str) -> "Node":
        node: Node = self
        for part in [p for p in path.split("/") if p]:
            child = node.children.get(part)
            if child is None:
                child = node.children[part] = Node("dir")
            node = child
        return node


_INODE_KINDS = {1: "dir", 2: "file", 3: "symlink", 4: "blkdev", 5: "chrdev",
                6: "fifo", 7: "socket", 8: "dir", 9: "file", 10: "symlink",
                11: "blkdev", 12: "chrdev", 13: "fifo", 14: "socket"}


class Reader:
    def __init__(self, data: bytes):
        self.data = data
        if len(data) < 96 or data[:4] != b"hsqs":
            raise SlimRootError("not a SquashFS image (bad magic): is this the hub's mtd3 backup?")
        sb = struct.unpack_from("<IIIIIHHHHHHQQQQQQQQ", data, 0)
        (self._magic, self.inode_count, self.mkfs_time, self.block_size, self.fragment_count,
         self.comp, self._blog, self._flags, self.id_count, major, minor, self.root_ref,
         self.bytes_used, self.id_start, self.xattr_start, self.inode_start,
         self.dir_start, self.frag_start, self.export_start) = sb
        if (major, minor) != (4, 0):
            raise SlimRootError(f"unsupported SquashFS version {major}.{minor} (expected 4.0)")
        if self.comp not in (COMP_GZIP, COMP_LZMA_LEGACY, COMP_XZ):
            raise SlimRootError(f"unsupported SquashFS compression id {self.comp}")
        if not (0 < self.bytes_used <= len(data)):
            raise SlimRootError("corrupt SquashFS: bad size in superblock")
        self.ids = self._read_ids()
        self.fragments = self._read_fragments()
        ends = sorted(p for p in (self.dir_start, self.frag_start, self.id_start,
                                   self.export_start, self.bytes_used)
                      if self.inode_start < p <= self.bytes_used)
        self.inode_bytes, self.inode_map = _load_table(
            data, self.comp, self.inode_start, ends[0] if ends else self.bytes_used)
        dir_end = min([p for p in (self.frag_start, self.export_start, self.id_start,
                                    self.bytes_used) if p > self.dir_start],
                      default=self.bytes_used)
        self.dir_bytes, self.dir_map = _load_table(data, self.comp, self.dir_start, dir_end)
        self._inode_cache: dict[int, Node] = {}

    # -- tables -------------------------------------------------------------
    def _read_ids(self) -> list[int]:
        if self.id_start in (0, 0xFFFFFFFFFFFFFFFF) or self.id_count == 0:
            return [0]
        n_blocks = (self.id_count + 2047) // 2048
        ids: list[int] = []
        for i in range(n_blocks):
            (ptr,) = struct.unpack_from("<Q", self.data, self.id_start + 8 * i)
            block, _ = _read_metadata(self.data, self.comp, ptr)
            ids.extend(struct.unpack_from(f"<{len(block) // 4}I", block, 0))
        return ids[: self.id_count] or [0]

    def _read_fragments(self) -> list[tuple[int, int]]:
        if self.fragment_count == 0 or self.frag_start in (0, 0xFFFFFFFFFFFFFFFF):
            return []
        n_blocks = (self.fragment_count + 511) // 512
        entries: list[tuple[int, int]] = []
        for i in range(n_blocks):
            (ptr,) = struct.unpack_from("<Q", self.data, self.frag_start + 8 * i)
            block, _ = _read_metadata(self.data, self.comp, ptr)
            for off in range(0, len(block) - 15, 16):
                start, size = struct.unpack_from("<QI", block, off)
                entries.append((start, size))
        return entries[: self.fragment_count]

    # -- inodes ---------------------------------------------------------------
    def _inode_pos(self, ref: int) -> int:
        block_rel, inner = ref >> 16, ref & 0xFFFF
        if block_rel not in self.inode_map:
            raise SlimRootError("corrupt SquashFS: inode reference outside inode table")
        return self.inode_map[block_rel] + inner

    def _parse_inode(self, ref: int) -> Node:
        if ref in self._inode_cache:
            return self._inode_cache[ref]
        buf, pos = self.inode_bytes, self._inode_pos(ref)
        itype, mode, uid_i, gid_i, mtime, _inum = struct.unpack_from("<HHHHII", buf, pos)
        pos += 16
        kind = _INODE_KINDS.get(itype)
        if kind is None:
            raise SlimRootError(f"corrupt SquashFS: unknown inode type {itype}")
        node = Node(kind, mode & 0o7777, mtime)
        node.uid = self.ids[uid_i] if uid_i < len(self.ids) else uid_i
        node.gid = self.ids[gid_i] if gid_i < len(self.ids) else gid_i
        self._inode_cache[ref] = node
        if itype in (1, 8):  # directory
            if itype == 1:
                start, _nl, size, off, _parent = struct.unpack_from("<IIHHI", buf, pos)
            else:
                _nl, size, start, _parent, _cnt, off, _idx = struct.unpack_from("<IIIHHHI", buf, pos)
            self._parse_dir_entries(node, start, off, max(size - 3, 0))
        elif itype in (2, 9):  # file
            if itype == 2:
                start, frag, off, fsize = struct.unpack_from("<IIII", buf, pos)
                nblocks = fsize // self.block_size if frag != NO_FRAGMENT else \
                    -(-fsize // self.block_size)
                block_sizes = struct.unpack_from(f"<{nblocks}I", buf, pos + 16) if nblocks else ()
            else:
                start, fsize, _sparse, _nl, frag, off = struct.unpack_from("<QQIIII", buf, pos)
                nblocks = fsize // self.block_size if frag != NO_FRAGMENT else \
                    -(-fsize // self.block_size)
                block_sizes = struct.unpack_from(f"<{nblocks}I", buf, pos + 32) if nblocks else ()
            node.data = self._read_file_data(start, block_sizes, frag, off, fsize)
        elif itype in (3, 10):  # symlink
            _nl, tsize = struct.unpack_from("<II", buf, pos)
            node.target = buf[pos + 8: pos + 8 + tsize].decode("utf-8", "surrogateescape")
            node.mode = 0o777
        elif itype in (4, 5, 11, 12):  # block/char device
            _nl, node.rdev = struct.unpack_from("<II", buf, pos)
        # fifo/socket (6,7,13,14) carry nothing more we need
        return node

    def _parse_dir_entries(self, node: Node, start_block: int, offset: int, total: int) -> None:
        if start_block not in self.dir_map:
            if total == 0:
                return
            raise SlimRootError("corrupt SquashFS: directory reference outside directory table")
        pos = self.dir_map[start_block] + offset
        end = pos + total
        buf = self.dir_bytes
        while pos < end:
            count, istart, _inum = struct.unpack_from("<III", buf, pos)
            pos += 12
            for _ in range(count + 1):
                ioff, _delta, itype, nsize = struct.unpack_from("<HhHH", buf, pos)
                name = buf[pos + 8: pos + 8 + nsize + 1].decode("utf-8", "surrogateescape")
                pos += 8 + nsize + 1
                if name in (".", ".."):
                    continue
                child_ref = (istart << 16) | ioff
                child = self._parse_inode(child_ref)
                # A hard-linked file is parsed once; give each extra name its
                # own copy so the writer never has to share an inode.
                if name in node.children:
                    continue
                if child_ref in self._inode_cache and any(
                        child is other for other in node.children.values()):
                    import copy as _copy

                    child = _copy.copy(child)
                    child.children = dict(child.children)
                node.children[name] = child

    def _read_file_data(self, start: int, block_sizes, frag: int, frag_off: int,
                        fsize: int) -> bytes:
        out = bytearray()
        offset = start
        for entry in block_sizes:
            if entry == 0:  # sparse hole
                out += b"\x00" * self.block_size
                continue
            size = entry & 0xFFFFFF
            raw = self.data[offset: offset + size]
            out += _decompress_block(self.comp, raw, bool(entry & 0x1000000), self.block_size)
            offset += size
        out = out[: len(block_sizes) * self.block_size]
        if frag != NO_FRAGMENT:
            if frag >= len(self.fragments):
                raise SlimRootError("corrupt SquashFS: fragment reference outside fragment table")
            fstart, fentry = self.fragments[frag]
            fsize_field = fentry & 0xFFFFFF
            raw = self.data[fstart: fstart + fsize_field]
            block = _decompress_block(self.comp, raw, bool(fentry & 0x1000000), self.block_size)
            tail = fsize - len(block_sizes) * self.block_size
            out += block[frag_off: frag_off + tail]
        if len(out) != fsize:
            raise SlimRootError("corrupt SquashFS: file data shorter than its inode size")
        return bytes(out)

    def root(self) -> Node:
        return self._parse_inode(self.root_ref)


def read_squashfs(data: bytes) -> Node:
    return Reader(data).root()


# --------------------------------------------------------------------------
# The slim-root edits (the same ones build-slim-root.sh makes)
# --------------------------------------------------------------------------

def _file_stats(root: Node) -> tuple[int, int]:
    files = [n for _p, n in root.walk() if n.kind == "file"]
    return len(files), sum(len(n.data) for n in files)


def _resolve(root: Node, path: str, depth: int = 8) -> str | None:
    cur = path
    for _ in range(depth):
        node = root.get(cur)
        if node is None or node.kind != "symlink":
            return cur if node is not None else None
        target = node.target
        cur = target if target.startswith("/") else posixpath.normpath(
            posixpath.join(posixpath.dirname(cur), target))
    return None


def mutate(root: Node, busybox: bytes, applets: list[str],
           overlay: dict[str, bytes]) -> dict:
    """Apply build-slim-root.sh's removals, BusyBox swap and overlay in memory."""
    removed: list[tuple[int, str]] = []
    modules = root.get(MODULES_DIR)
    if modules is not None and modules.kind == "dir":
        for path, node in sorted(modules.walk(MODULES_DIR)):
            if node.kind == "file":
                removed.append((len(node.data), path))
        parent = root.get("/lib/modules")
        if parent is not None:
            parent.children.pop("2.6.31-g89d565c", None)
    wpa = root.get("/usr/sbin/wpa_supplicant")
    if wpa is not None and wpa.kind == "file":
        removed.append((len(wpa.data), "/usr/sbin/wpa_supplicant"))
        root.get("/usr/sbin").children.pop("wpa_supplicant", None)
    removed.sort(key=lambda item: item[1])

    usbhid = root.get("/usr/bin/usbhid")
    if usbhid is not None and usbhid.kind == "file":
        link = Node("symlink", 0o777)
        link.target = USBHID_TARGET
        root.get("/usr/bin").children["usbhid"] = link

    for rel, data in sorted(overlay.items()):
        path = "/" + rel.strip("/")
        parent = root.ensure_dir(posixpath.dirname(path))
        node = Node("file", 0o644)
        node.data = data
        parent.children[posixpath.basename(path)] = node

    bb = root.get("/bin/busybox")
    if bb is None or bb.kind != "file":
        raise SlimRootError("the stock root has no /bin/busybox to replace")
    bb.data = busybox
    bb.mode = 0o755

    added = kept = 0
    for rel in applets:
        if not rel.startswith("/"):
            raise SlimRootError(f"applet list entry is not an absolute path: {rel!r}")
        if root.get(rel) is not None:
            kept += 1
            continue
        parent = root.ensure_dir(posixpath.dirname(rel))
        link = Node("symlink", 0o777)
        link.target = posixpath.relpath("/bin/busybox", posixpath.dirname(rel))
        parent.children[posixpath.basename(rel)] = link
        added += 1
    return {"removed": removed, "removed_bytes": sum(s for s, _p in removed),
            "applets_added": added, "applets_kept": kept}


# --------------------------------------------------------------------------
# Static verification (build-slim-root.sh's checks, in pure Python)
# --------------------------------------------------------------------------

def _elf_needed(data: bytes) -> list[str] | None:
    """DT_NEEDED library names of an ELF image, or None if data is not ELF."""
    if len(data) < 52 or data[:4] != b"\x7fELF":
        return None
    is64, little = data[4] == 2, data[5] == 1
    en = "<" if little else ">"
    try:
        if is64:
            phoff, = struct.unpack_from(en + "Q", data, 32)
            phentsize, phnum = struct.unpack_from(en + "HH", data, 54)
        else:
            phoff, = struct.unpack_from(en + "I", data, 28)
            phentsize, phnum = struct.unpack_from(en + "HH", data, 42)
        loads, dynamic = [], None
        for i in range(phnum):
            off = phoff + i * phentsize
            if is64:
                ptype, _flags, poff, vaddr, _pa, filesz = struct.unpack_from(en + "IIQQQQ", data, off)
            else:
                ptype, poff, vaddr, _pa, filesz = struct.unpack_from(en + "IIIII", data, off)
            if ptype == 1:
                loads.append((vaddr, poff, filesz))
            elif ptype == 2:
                dynamic = (poff, filesz)
        if dynamic is None:
            return []
        needed_offsets, strtab_addr = [], None
        fmt, step = (en + "qQ", 16) if is64 else (en + "iI", 8)
        for off in range(dynamic[0], dynamic[0] + dynamic[1], step):
            tag, val = struct.unpack_from(fmt, data, off)
            if tag == 0:
                break
            if tag == 1:
                needed_offsets.append(val)
            elif tag == 5:
                strtab_addr = val
        if not needed_offsets or strtab_addr is None:
            return []

        def v2o(addr: int) -> int:
            for vaddr, poff, filesz in loads:
                if vaddr <= addr < vaddr + filesz:
                    return poff + (addr - vaddr)
            raise SlimRootError("ELF dynamic string table outside its segments")

        strtab = v2o(strtab_addr)
        names = []
        for noff in needed_offsets:
            end = data.index(b"\x00", strtab + noff)
            names.append(data[strtab + noff: end].decode("utf-8", "replace"))
        return names
    except (struct.error, ValueError, IndexError) as exc:
        raise SlimRootError(f"could not parse an ELF binary in the slim root: {exc}") from exc


def elf_machine(data: bytes) -> int:
    if len(data) < 20 or data[:4] != b"\x7fELF":
        raise SlimRootError("/bin/busybox is not an ELF binary")
    en = "<" if data[5] == 1 else ">"
    return struct.unpack_from(en + "H", data, 18)[0]


def verify_tree(root: Node, applets: list[str], expected_dev_nodes: int) -> dict:
    for rel in REQUIRED_PATHS:
        if root.get(rel) is None:
            raise SlimRootError(f"required 6.18 userland path missing from slim root: {rel}")
    paths = [p for p, _n in root.walk()]
    if not any("luaworks" in p.lower() or p.endswith(".lua") for p in paths):
        raise SlimRootError("Lua engine files missing from slim root")
    if not any(posixpath.basename(p).startswith("csr8811") and p.endswith(".psr") for p in paths):
        raise SlimRootError("CSR8811 Bluetooth firmware .psr files missing from slim root")

    dev_nodes = [n for _p, n in root.walk() if n.kind in ("chrdev", "blkdev")]
    if len(dev_nodes) != expected_dev_nodes:
        raise SlimRootError(
            f"device nodes not preserved: {len(dev_nodes)} in the slim root, "
            f"{expected_dev_nodes} in the stock root")
    if root.get("/dev/console") is None:
        raise SlimRootError("device node /dev/console missing from slim root")

    bb = root.get("/bin/busybox")
    if elf_machine(bb.data) != 8:  # EM_MIPS
        raise SlimRootError("/bin/busybox is not a MIPS ELF")
    missing_links = [rel for rel in applets
                     if root.get(rel) is None or _resolve(root, rel) != "/bin/busybox"]
    if missing_links:
        raise SlimRootError(
            f"applet links missing or not pointing at /bin/busybox: {missing_links[:10]}")
    for extra in ("/bin/busybox-extra", "/data/codex/bin/busybox-extra"):
        if root.get(extra) is not None:
            raise SlimRootError(f"retired {extra} is still in the slim root")

    usbhid = root.get("/usr/bin/usbhid")
    if usbhid is None or usbhid.kind != "symlink" or usbhid.target != USBHID_TARGET:
        raise SlimRootError("/usr/bin/usbhid is not the link to melodious-usbd "
                            "(the stock usbhid would run)")
    if root.get(MODULES_DIR) is not None:
        raise SlimRootError(f"{MODULES_DIR} is still in the slim root")
    if root.get("/usr/sbin/wpa_supplicant") is not None:
        raise SlimRootError("/usr/sbin/wpa_supplicant is still in the slim root")

    mgr = root.get("/opt/luaworks/works/usbmgr.lua")
    text = mgr.data.decode("utf-8", "replace").replace("-- ", "")
    for bad in ("execute", "os.execute", "killall", "getHostName", "rmmod", "insmod"):
        if bad in text:
            raise SlimRootError(f"usbmgr.lua still mentions {bad!r}: the stock module, not the stub")
    for rel in ("/etc/modules", "/etc/modules.wlan"):
        node = root.get(rel)
        listed = [line.split()[0] for line in node.data.decode("utf-8", "replace").splitlines()
                  if line.strip() and not line.lstrip().startswith("#")]
        if listed:
            raise SlimRootError(f"{rel} still lists modules to load: {listed[:5]}")

    available: set[str] = set()
    for libdir in ("/lib", "/usr/lib", "/opt/logitech/lib"):
        node = root.get(libdir)
        if node is not None and node.kind == "dir":
            available.update(node.children)
    missing_libs, elf_checked = [], 0
    for path, node in root.walk():
        if node.kind != "file":
            continue
        needed = _elf_needed(node.data)
        if needed is None:
            continue
        elf_checked += 1
        missing_libs.extend((path, lib) for lib in needed if lib not in available)
    if missing_libs:
        raise SlimRootError(f"missing DT_NEEDED libraries in slim root: {missing_libs[:10]}")
    return {"elf_checked": elf_checked, "dev_nodes": len(dev_nodes),
            "applet_links": len(applets)}


def tree_manifest(root: Node) -> dict[str, tuple]:
    """path -> (kind, mode, payload digest/target/rdev) for tree comparisons."""
    out: dict[str, tuple] = {}
    for path, node in root.walk():
        if node.kind == "file":
            payload: object = (len(node.data), hashlib.sha256(node.data).hexdigest())
        elif node.kind == "symlink":
            payload = node.target
        elif node.kind in ("chrdev", "blkdev"):
            payload = node.rdev
        else:
            payload = None
        out[path] = (node.kind, node.mode, payload)
    return out


# --------------------------------------------------------------------------
# SquashFS writing (4.0, XZ, 256 KiB blocks, fragment tail packing)
# --------------------------------------------------------------------------

_TYPE_ID = {"dir": 1, "file": 2, "symlink": 3, "blkdev": 4, "chrdev": 5,
            "fifo": 6, "socket": 7}


def _xz(data: bytes, dict_size: int) -> bytes:
    return lzma.compress(data, format=lzma.FORMAT_XZ, check=lzma.CHECK_CRC32,
                         filters=[{"id": lzma.FILTER_LZMA2,
                                   "dict_size": dict_size, "preset": 6}])


def _store_block(data: bytes, dict_size: int) -> tuple[bytes, bool]:
    packed = _xz(data, dict_size)
    return (data, True) if len(packed) >= len(data) else (packed, False)


def _metadata_layout(stream: bytes) -> tuple[bytes, list[int]]:
    """Compress a metadata stream; returns (blob, compressed offset of each
    8 KiB block relative to the table start)."""
    blob = bytearray()
    starts: list[int] = []
    for off in range(0, len(stream), METADATA_SIZE):
        chunk = stream[off: off + METADATA_SIZE]
        starts.append(len(blob))
        stored, raw = _store_block(chunk, METADATA_SIZE)
        blob += struct.pack("<H", len(stored) | (0x8000 if raw else 0)) + stored
    return bytes(blob), starts


def _metadata_loc(starts: list[int], decompressed_off: int) -> tuple[int, int]:
    return starts[decompressed_off // METADATA_SIZE], decompressed_off % METADATA_SIZE


def write_squashfs(root: Node, max_bytes: int = MAX_BYTES) -> bytes:
    ordered: list[tuple[str, Node, Node | None]] = []

    def visit(path: str, node: Node, parent: Node | None) -> None:
        ordered.append((path, node, parent))
        if node.kind == "dir":
            for name in sorted(node.children):
                visit((path + "/" + name) if path != "/" else "/" + name,
                      node.children[name], node)

    visit("/", root, None)
    inode_number = {id(node): i + 1 for i, (_p, node, _par) in enumerate(ordered)}
    parent_of = {id(node): parent for _p, node, parent in ordered}

    # --- file data and fragments -------------------------------------------
    data_area = bytearray()
    frag_entries: list[tuple[int, int]] = []
    frag_current = bytearray()
    file_info: dict[int, tuple[int, list[int], int, int]] = {}

    def flush_fragment() -> None:
        nonlocal frag_current
        if not frag_current:
            return
        padded = bytes(frag_current) + b"\x00" * (BLOCK_SIZE - len(frag_current))
        stored, raw = _store_block(padded, BLOCK_SIZE)
        frag_entries.append((96 + len(data_area),
                             len(stored) | (0x1000000 if raw else 0)))
        data_area.extend(stored)
        frag_current = bytearray()

    for _path, node, _parent in ordered:
        if node.kind != "file":
            continue
        start = 96 + len(data_area)
        blocks: list[int] = []
        nfull = len(node.data) // BLOCK_SIZE
        for i in range(nfull):
            chunk = node.data[i * BLOCK_SIZE: (i + 1) * BLOCK_SIZE]
            if not chunk.strip(b"\x00"):
                blocks.append(0)  # sparse hole
                continue
            stored, raw = _store_block(chunk, BLOCK_SIZE)
            blocks.append(len(stored) | (0x1000000 if raw else 0))
            data_area.extend(stored)
        tail = node.data[nfull * BLOCK_SIZE:]
        frag_index, frag_offset = NO_FRAGMENT, 0
        if tail:
            if len(frag_current) + len(tail) > BLOCK_SIZE:
                flush_fragment()
            frag_index = len(frag_entries)
            frag_offset = len(frag_current)
            frag_current.extend(tail)
        file_info[id(node)] = (start, blocks, frag_index, frag_offset)
    flush_fragment()

    # --- directory stream ----------------------------------------------------
    def dir_entries_stream(refs: dict[int, tuple[int, int]]) -> tuple[bytes, dict[int, int]]:
        stream = bytearray()
        seg_off: dict[int, int] = {}
        for _path, node, _parent in ordered:
            if node.kind != "dir":
                continue
            seg_off[id(node)] = len(stream)
            group_start: int | None = None
            group: list[tuple[Node, str]] = []

            def emit(group: list[tuple[Node, str]]) -> None:
                if not group:
                    return
                first = group[0][0]
                comp_rel, _inner = refs[id(first)]
                stream.extend(struct.pack("<III", len(group) - 1, comp_rel,
                                          inode_number[id(first)]))
                for child, name in group:
                    _cr, inner = refs[id(child)]
                    delta = inode_number[id(child)] - inode_number[id(first)]
                    encoded = name.encode("utf-8", "surrogateescape")
                    stream.extend(struct.pack("<HhHH", inner, delta,
                                              _TYPE_ID[child.kind], len(encoded) - 1))
                    stream.extend(encoded)

            for name in sorted(node.children):
                child = node.children[name]
                comp_rel, _inner = refs[id(child)]
                if group and (comp_rel != group_start or len(group) >= 256):
                    emit(group)
                    group = []
                if not group:
                    group_start = comp_rel
                group.append((child, name))
            emit(group)
        return bytes(stream), seg_off

    # --- inode stream (iterated with the directory stream until stable) -----
    def inode_stream(dir_locs: dict[int, tuple[int, int]]) -> tuple[bytes, dict[int, int]]:
        stream = bytearray()
        offsets: dict[int, int] = {}
        for _path, node, _parent in ordered:
            offsets[id(node)] = len(stream)
            parent = parent_of[id(node)]
            stream.extend(struct.pack("<HHHHII", _TYPE_ID[node.kind], node.mode, 0, 0,
                                      node.mtime, inode_number[id(node)]))
            if node.kind == "dir":
                nlink = 2 + sum(1 for c in node.children.values() if c.kind == "dir")
                start_block, off = dir_locs.get(id(node), (0, 0))
                size = dir_sizes[id(node)]
                parent_inum = inode_number[id(parent)] if parent is not None else 1
                if size <= 0xFFFF:
                    stream.extend(struct.pack("<IIHHI", start_block, nlink, size, off,
                                              parent_inum))
                else:  # extended directory: 32-bit size, no index entries
                    stream[-16:] = struct.pack("<HHHHII", 8, node.mode, 0, 0,
                                               node.mtime, inode_number[id(node)])
                    stream.extend(struct.pack("<IIIHHHI", nlink, size, start_block,
                                              parent_inum, 0, off, 0))
            elif node.kind == "file":
                start, blocks, frag_index, frag_offset = file_info[id(node)]
                stream.extend(struct.pack("<IIII", start, frag_index, frag_offset,
                                          len(node.data)))
                stream.extend(struct.pack(f"<{len(blocks)}I", *blocks))
            elif node.kind == "symlink":
                target = node.target.encode("utf-8", "surrogateescape")
                stream.extend(struct.pack("<II", 1, len(target)) + target)
            elif node.kind in ("chrdev", "blkdev"):
                stream.extend(struct.pack("<II", 1, node.rdev))
            else:  # fifo, socket
                stream.extend(struct.pack("<I", 1))
        return bytes(stream), offsets

    # Directory entry sizes are fixed once child inode locations are known in
    # decompressed terms; compute entry-stream lengths from a zero-ref pass.
    zero_refs = {id(node): (0, 0) for _p, node, _par in ordered}
    _probe, seg_probe = dir_entries_stream(zero_refs)
    dir_sizes: dict[int, int] = {}
    ordered_dirs = [node for _p, node, _par in ordered if node.kind == "dir"]
    for i, node in enumerate(ordered_dirs):
        end = seg_probe[id(ordered_dirs[i + 1])] if i + 1 < len(ordered_dirs) else len(_probe)
        dir_sizes[id(node)] = (end - seg_probe[id(node)]) + 3

    dir_locs: dict[int, tuple[int, int]] = {id(n): (0, 0) for n in ordered_dirs}
    inode_blob = dir_blob = b""
    refs: dict[int, tuple[int, int]] = {}
    for _attempt in range(12):
        istream, ioffsets = inode_stream(dir_locs)
        inode_blob, istarts = _metadata_layout(istream)
        refs = {nid: _metadata_loc(istarts, off) for nid, off in ioffsets.items()}
        dstream, dseg = dir_entries_stream(refs)
        dir_blob, dstarts = _metadata_layout(dstream)
        new_locs = {nid: _metadata_loc(dstarts, off) for nid, off in dseg.items()}
        new_sizes = {}
        for i, node in enumerate(ordered_dirs):
            end = dseg[id(ordered_dirs[i + 1])] if i + 1 < len(ordered_dirs) else len(dstream)
            new_sizes[id(node)] = (end - dseg[id(node)]) + 3
        if new_locs == dir_locs and new_sizes == dir_sizes:
            break
        dir_locs, dir_sizes = new_locs, new_sizes
    else:
        raise SlimRootError("internal error: squashfs layout did not settle")

    # --- fragment and id tables ----------------------------------------------
    frag_stream = b"".join(struct.pack("<QII", start, entry, 0)
                           for start, entry in frag_entries)
    frag_blob, _fs = _metadata_layout(frag_stream)
    frag_block_count = max(1, -(-len(frag_stream) // METADATA_SIZE)) if frag_stream else 0
    id_blob, _is = _metadata_layout(struct.pack("<I", 0))

    # Metadata blocks sit before their index tables (fragment, then id),
    # each index immediately after its blocks, as mksquashfs lays them out.
    inode_start = 96 + len(data_area)
    dir_start = inode_start + len(inode_blob)
    frag_blocks_start = dir_start + len(dir_blob)
    frag_start = frag_blocks_start + len(frag_blob)
    frag_lookup_len = 8 * frag_block_count
    id_start = frag_start + frag_lookup_len + len(id_blob)
    bytes_used = id_start + 8

    frag_lookup = b"".join(struct.pack("<Q", frag_blocks_start + rel)
                           for rel in _metadata_starts(frag_stream)) if frag_stream else b""
    image = bytearray(bytes_used)
    root_comp, root_inner = refs[id(root)]
    superblock = struct.pack(
        "<IIIIIHHHHHHQQQQQQQQ", 0x73717368, len(ordered), SOURCE_DATE_EPOCH,
        BLOCK_SIZE, len(frag_entries), COMP_XZ, 18, 0x0200 | 0x0040, 1, 4, 0,
        (root_comp << 16) | root_inner, bytes_used, id_start,
        0xFFFFFFFFFFFFFFFF, inode_start, dir_start, frag_start,
        0xFFFFFFFFFFFFFFFF)
    image[0:96] = superblock
    image[96: 96 + len(data_area)] = data_area
    image[inode_start: inode_start + len(inode_blob)] = inode_blob
    image[dir_start: dir_start + len(dir_blob)] = dir_blob
    image[frag_blocks_start: frag_blocks_start + len(frag_blob)] = frag_blob
    image[frag_start: frag_start + len(frag_lookup)] = frag_lookup
    image[frag_start + frag_lookup_len: frag_start + frag_lookup_len + len(id_blob)] = id_blob
    image[id_start: id_start + 8] = struct.pack("<Q", frag_start + frag_lookup_len)
    if len(image) > max_bytes:
        raise SlimRootError(
            f"slim root is {len(image)} bytes, over the Layout R mtd3 limit of "
            f"{max_bytes} bytes ({len(image) - max_bytes} bytes too big); "
            "refusing before any hub write")
    padded = bytes(image) + b"\x00" * (-len(image) % 4096)
    if len(padded) > max_bytes:
        raise SlimRootError(
            f"slim root is {len(padded)} bytes once padded, over the Layout R "
            f"mtd3 limit of {max_bytes} bytes; refusing before any hub write")
    return padded


def _metadata_starts(stream: bytes) -> list[int]:
    _blob, starts = _metadata_layout(stream)
    return starts


# --------------------------------------------------------------------------
# Top level: read the owner's backup, mutate, verify, pack
# --------------------------------------------------------------------------

def _read_overlay(overlay_dir: Path) -> dict[str, bytes]:
    overlay: dict[str, bytes] = {}
    if not overlay_dir.is_dir():
        raise SlimRootError(f"slim-root overlay not found: {overlay_dir} "
                            "(run the builder from the Melodious hub release files)")
    for path in sorted(overlay_dir.rglob("*")):
        if path.is_file():
            overlay[path.relative_to(overlay_dir).as_posix()] = path.read_bytes()
    if not overlay:
        raise SlimRootError(f"slim-root overlay is empty: {overlay_dir}")
    return overlay


def _check_busybox_pin(busybox: bytes, pin_path: Path | None) -> None:
    # A missing pin file is not a refusal: the hub release zip does not ship
    # build/pins, and release.py already checked the zipped binary against
    # this pin when the release was made (the zip's own checksums cover it
    # on the way to this PC). A pin that is present must match.
    if pin_path is None or not pin_path.is_file():
        return
    text = pin_path.read_text()
    sha = next((ln.split("=", 1)[1].strip() for ln in text.splitlines()
                if ln.startswith("SHA256=")), None)
    size = next((ln.split("=", 1)[1].strip() for ln in text.splitlines()
                 if ln.startswith("SIZE=")), None)
    if sha is None or size is None:
        raise SlimRootError(f"{pin_path}: expected SHA256= and SIZE= lines")
    if hashlib.sha256(busybox).hexdigest() != sha or len(busybox) != int(size):
        raise SlimRootError(
            "the BusyBox 1.37 binary does not match build/pins/busybox "
            f"(SHA-256 {hashlib.sha256(busybox).hexdigest()}, {len(busybox)} bytes); "
            "refusing to build the slim root from an unpinned binary")


def build_slim_root(mtd3_path, busybox_path, applets_path, overlay_dir, out_sqfs_path,
                    busybox_pin_path=None, max_bytes: int = MAX_BYTES) -> dict:
    """Build slim-root-extra.sqfs from the owner's own mtd3.bin.

    Only mtd3_path supplies stock (Logitech) content. The BusyBox binary, its
    applet list and the overlay are Melodious's own release inputs. Raises
    SlimRootError with a plain message on any refusal, before anything is
    written anywhere near a hub."""
    mtd3_path, busybox_path = Path(mtd3_path), Path(busybox_path)
    applets_path, overlay_dir, out_sqfs_path = Path(applets_path), Path(overlay_dir), Path(out_sqfs_path)
    for label, path in (("stock root backup (mtd3.bin)", mtd3_path),
                        ("BusyBox 1.37 binary", busybox_path),
                        ("BusyBox applet list", applets_path)):
        if not path.is_file():
            raise SlimRootError(f"{label} not found: {path}")
    busybox = busybox_path.read_bytes()
    _check_busybox_pin(busybox, Path(busybox_pin_path) if busybox_pin_path else None)
    try:
        applets = [ln.strip() for ln in applets_path.read_text().splitlines() if ln.strip()]
    except OSError as exc:
        raise SlimRootError(f"could not read the BusyBox applet list: {exc}") from exc
    if not applets:
        raise SlimRootError(f"BusyBox applet list is empty: {applets_path}")
    overlay = _read_overlay(overlay_dir)

    try:
        reader = Reader(mtd3_path.read_bytes())
        root = reader.root()
    except SlimRootError:
        raise
    except Exception as exc:  # lzma/struct errors on a foreign image
        raise SlimRootError(
            f"could not read the stock root backup {mtd3_path}: {exc}. "
            "This does not look like the hub's 4.15.600 mtd3 backup; "
            "refusing before any hub write") from exc

    # Firmware preflight: refuse an unknown layout before touching anything.
    for marker, kind in ((MODULES_DIR, "dir"), ("/usr/bin/hal", "file"),
                         ("/bin/busybox", "file")):
        node = root.get(marker)
        if node is None or node.kind != kind:
            raise SlimRootError(
                f"unsupported firmware layout in {mtd3_path}: expected {marker} "
                "(stock 4.15.600). Refusing before any hub write")

    input_dev_nodes = sum(1 for _p, n in root.walk() if n.kind in ("chrdev", "blkdev"))
    files_before, bytes_before = _file_stats(root)
    info = mutate(root, busybox, applets, overlay)
    files_after, bytes_after = _file_stats(root)
    checks = verify_tree(root, applets, input_dev_nodes)

    image = write_squashfs(root, max_bytes=max_bytes)

    # Round-trip: read our own image back and prove the key paths survived.
    try:
        back = read_squashfs(image)
    except Exception as exc:
        raise SlimRootError(f"the slim root just built does not read back: {exc}") from exc
    verify_tree(back, applets, input_dev_nodes)
    if tree_manifest(back) != tree_manifest(root):
        raise SlimRootError("the slim root just built does not match the verified tree")

    out_sqfs_path.parent.mkdir(parents=True, exist_ok=True)
    out_sqfs_path.write_bytes(image)
    sha = hashlib.sha256(image).hexdigest()
    Path(str(out_sqfs_path) + ".sha256").write_text(sha + "\n")
    return {
        "out": str(out_sqfs_path), "sha256": sha, "size": len(image),
        "max_bytes": max_bytes, "spare_bytes": max_bytes - len(image),
        "files_before": files_before, "bytes_before": bytes_before,
        "files_after": files_after, "bytes_after": bytes_after,
        "removed": info["removed"], "removed_bytes": info["removed_bytes"],
        "applets_added": info["applets_added"], "applets_kept": info["applets_kept"],
        "elf_checked": checks["elf_checked"], "dev_nodes": checks["dev_nodes"],
        "input_inodes": reader.inode_count,
    }


def main(argv: list[str] | None = None) -> int:
    here = Path(__file__).resolve()
    repo = here.parents[3]
    parser = argparse.ArgumentParser(
        description="Build Layout R's slim root locally from your own hub backup "
                    "(nothing Logitech is downloaded or published).")
    parser.add_argument("--mtd3", required=True, help="your backed-up mtd3.bin")
    parser.add_argument("--out", required=True, help="where to write slim-root-extra.sqfs")
    parser.add_argument("--busybox", default=str(repo / "third_party/busybox-1.37.0/busybox"))
    parser.add_argument("--applets", default=str(repo / "third_party/busybox-1.37.0/applets.txt"))
    parser.add_argument("--overlay", default=str(here.parents[1] / "slim-root-files"))
    parser.add_argument("--pin", default=str(repo / "build/pins/busybox"),
                        help="BusyBox pin file to check the binary against (empty: skip)")
    parser.add_argument("--max-bytes", type=int, default=MAX_BYTES)
    args = parser.parse_args(argv)
    try:
        result = build_slim_root(
            args.mtd3, args.busybox, args.applets, args.overlay, args.out,
            busybox_pin_path=args.pin or None, max_bytes=args.max_bytes)
    except SlimRootError as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1
    print(f"slim-root-extra.sqfs: {result['size']} bytes "
          f"({result['spare_bytes']} bytes spare under {result['max_bytes']}), "
          f"sha256={result['sha256']}")
    print(f"files before: {result['files_before']} ({result['bytes_before']} B); "
          f"after: {result['files_after']} ({result['bytes_after']} B); "
          f"removed {len(result['removed'])} files ({result['removed_bytes']} B); "
          f"applet links: {result['applets_added']} added, {result['applets_kept']} kept; "
          f"ELF DT_NEEDED checked: {result['elf_checked']}; "
          f"device nodes: {result['dev_nodes']}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
