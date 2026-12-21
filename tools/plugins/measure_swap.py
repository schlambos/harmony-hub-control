#!/usr/bin/env python3
"""What a first-party plugin swap costs on a hub's flash, in raw bytes and as the installer's JFFS2 model
estimates it (one zlib node per 4 KiB page, 4-byte aligned; install_webui.flash_estimate).

  python3 tools/plugins/measure_swap.py [--plugin webos|androidtv] [--old-daemon PATH]

The old daemon is read from PATH, or from `git show origin/next:payload/bin/<daemon>`, or origin/main.
The plugin package is read from the plugin repository's pinned source commit. The swap is: the daemon
and its service script go; the installed plugin (worker + manifest), its vault records and
bundled_plugins.sh arrive. plugin-service is the framework itself, not the swap, and is listed apart.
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
    ap.add_argument("--plugin", choices=("webos", "androidtv"), default="webos")
    args = ap.parse_args()
    old_bin, old_svc = f"codex_{args.plugin}", f"{args.plugin}_service.sh"
    daemon = args.old_daemon.read_bytes() if args.old_daemon else (
        git_blob("origin/main", f"payload/bin/{old_bin}") or git_blob("origin/next", f"payload/bin/{old_bin}"))
    service = git_blob("origin/main", f"payload/scripts/{old_svc}") or git_blob("origin/next", f"payload/scripts/{old_svc}")
    if daemon is None or service is None:
        print(f"measure_swap: the old {old_bin} / {old_svc} are not in git here (fetch origin)", file=sys.stderr)
        return 2
    package_path = f"payload/plugins/com.melodious.{args.plugin}.mpk"
    mpk = git_blob("fca4a3b0c716b7039fdba8556eb38d5a0e00304b", package_path)
    if mpk is None:
        print(f"measure_swap: {package_path} is not in the pinned plugin source commit", file=sys.stderr)
        return 2
    mlen = struct.unpack(">I", mpk[4:8])[0]
    manifest, worker = mpk[8:8 + mlen], mpk[8 + mlen:]
    # The Android TV swap also carries the hub identity and, per TV, its certificate and
    # input profile into the vault: the vault side of the swap is what the worker stores.
    vault_bytes = 150 if args.plugin == "webos" else 150 + 1190 + 729 + 1200
    rows = [
        (f"removed  {old_bin}", -len(daemon), -inst.flash_estimate(daemon, old_bin)),
        (f"removed  {old_svc}", -len(service), -inst.flash_estimate(service, old_svc)),
        ("added    plugin slot worker", len(worker), inst.flash_estimate(worker, "worker")),
        ("added    plugin slot manifest.json", len(manifest), inst.flash_estimate(manifest, "manifest.json")),
        ("added    vault records (one TV)", vault_bytes, inst.flash_estimate(b"x" * vault_bytes, "tvs.tsv")),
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
