#!/usr/bin/env python3
"""Pack a manifest and a worker executable into an MPK1 package.

    make_mpk.py MANIFEST.json WORKER OUT.mpk

The manifest is re-encoded as compact JSON (sorted by nothing: member order is
kept) so the package bytes only depend on the manifest's content and the worker.
MPK1 is ASCII "MPK1", a 4-byte big-endian manifest length, the manifest, then
the executable (docs/PLUGINS.md). The 256 KiB total and 16 KiB manifest limits
are checked here so a package that the hub would refuse fails at build time.
"""
from __future__ import annotations

import json
import struct
import sys
from pathlib import Path

PACKAGE_MAX = 256 * 1024
MANIFEST_MAX = 16 * 1024


def pack(manifest_path: Path, worker_path: Path) -> bytes:
    manifest = json.dumps(json.loads(manifest_path.read_text()), separators=(",", ":"),
                          ensure_ascii=True).encode()
    worker = worker_path.read_bytes()
    if len(manifest) > MANIFEST_MAX:
        raise SystemExit(f"manifest is {len(manifest)} bytes; the limit is {MANIFEST_MAX}")
    package = b"MPK1" + struct.pack(">I", len(manifest)) + manifest + worker
    if len(package) > PACKAGE_MAX:
        raise SystemExit(f"package is {len(package)} bytes; the limit is {PACKAGE_MAX}")
    return package


def main(argv: list[str]) -> int:
    if len(argv) != 4:
        print(__doc__, file=sys.stderr)
        return 2
    package = pack(Path(argv[1]), Path(argv[2]))
    Path(argv[3]).write_bytes(package)
    print(f"{argv[3]}: {len(package)} bytes (limit {PACKAGE_MAX})")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
