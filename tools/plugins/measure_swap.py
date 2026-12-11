#!/usr/bin/env python3
"""What the LG webOS plugin swap costs on a hub's flash, in raw bytes and as the installer's JFFS2 model
estimates it (one zlib node per 4 KiB page, 4-byte aligned; install_webui.flash_estimate).

  python3 tools/plugins/measure_swap.py [--old-daemon PATH]

The old daemon is read from PATH, or from `git show origin/next:payload/bin/codex_webos`, or origin/main.
The swap is: the codex_webos daemon and webos_service.sh go; the installed plugin (worker + manifest), its
vault record, the stamp and bundled_plugins.sh arrive. plugin-service is the framework itself, not the
swap, and is listed apart.
"""
from __future__ import annotations

import argparse
import struct
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
import install_webui as inst  # noqa: E402


def git_blob(ref: str, path: str) -> bytes | None:
    r = subprocess.run(["git", "show", f"{ref}:{path}"], cwd=ROOT, capture_output=True)
    return r.stdout if r.returncode == 0 and r.stdout else None


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--old-daemon", type=Path)
    args = ap.parse_args()
    daemon = args.old_daemon.read_bytes() if args.old_daemon else (
        git_blob("origin/main", "payload/bin/codex_webos") or git_blob("origin/next", "payload/bin/codex_webos"))
    service = git_blob("origin/main", "payload/scripts/webos_service.sh") or git_blob("origin/next", "payload/scripts/webos_service.sh")
    if daemon is None or service is None:
        print("measure_swap: the old codex_webos / webos_service.sh are not in git here (fetch origin)", file=sys.stderr)
        return 2
    mpk = (ROOT / "payload/plugins/com.melodious.webos.mpk").read_bytes()
    mlen = struct.unpack(">I", mpk[4:8])[0]
    manifest, worker = mpk[8:8 + mlen], mpk[8 + mlen:]
    rows = [
        ("removed  codex_webos", -len(daemon), -inst.flash_estimate(daemon, "codex_webos")),
        ("removed  webos_service.sh", -len(service), -inst.flash_estimate(service, "webos_service.sh")),
        ("added    plugin slot worker", len(worker), inst.flash_estimate(worker, "worker")),
        ("added    plugin slot manifest.json", len(manifest), inst.flash_estimate(manifest, "manifest.json")),
        ("added    vault tvs.tsv (one TV)", 150, inst.flash_estimate(b"x" * 150, "tvs.tsv")),
        ("added    stamp", 33, inst.flash_estimate(b"x" * 33, "com.melodious.webos.stamp")),
    ]
    script = (ROOT / "payload/scripts/bundled_plugins.sh").read_bytes()
    rows.append(("added    bundled_plugins.sh", len(script), inst.flash_estimate(script, "bundled_plugins.sh")))
    raw = sum(r[1] for r in rows)
    est = sum(r[2] for r in rows)
    for name, a, b in rows:
        print(f"{name:40s} {a:>9d} raw  {b:>9d} JFFS2 est")
    print(f"{'NET of the swap':40s} {raw:>+9d} raw  {est:>+9d} JFFS2 est")
    ps = (ROOT / "payload/bin/plugin-service").stat().st_size
    print(f"(plugin-service, the framework itself, not the swap: {ps} raw, "
          f"{inst.flash_estimate((ROOT / 'payload/bin/plugin-service').read_bytes(), 'plugin-service')} JFFS2 est)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
