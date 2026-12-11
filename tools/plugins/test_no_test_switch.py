#!/usr/bin/env python3
"""Prove the shipped plugin-service was built without the test-only switch.

PLUGIN_TEST_NO_CHROOT (payload/source/plugins/supervisor.c) makes the supervisor
start workers without the chroot, the privilege drop and the resource limits.
It exists only so tools/hub-emu can run a real MIPS worker under qemu-user, and
a production binary must never contain it. A build with the switch carries the
marker string below; a build without it cannot. This checks:

  1. the shipped payload/bin/plugin-service does not contain the marker,
  2. no shipped recipe (repin.sh, the CI rebuild script, the installers, the
     release tooling) defines the macro or names the test build, and
  3. the detector works: a build WITH the switch (made by the test-only recipe)
     does contain the marker, so a missing marker means something.

Check 3 needs a compiler and is skipped, loudly, without one.

    python3 tools/plugins/test_no_test_switch.py [--test-service PATH]
"""
from __future__ import annotations

import argparse
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
MARKER = b"MELODIOUS_TEST_ONLY=PLUGIN_TEST_NO_CHROOT"
SWITCH = b"PLUGIN_TEST_NO_CHROOT"
SHIPPED = ROOT / "payload/bin/plugin-service"
#: Files that build or ship a production artifact. The switch may appear only in
#: the test-only recipe, the supervisor source that defines it, and this check.
PRODUCTION_RECIPES = [
    "tools/repin.sh", "tools/absorb_main.sh", "build/build_harmony_tools_kali.sh", "tools/ci/rebuild_check.sh",
    "install_webui.py", "install_webui.ps1", "tools/releases/release.py", "tools/plugins/build_webos_plugin.sh",
    "desktop/src/hub-update.js", "desktop/src/hub-update/hub_update.sh",
]


def check_shipped() -> list[str]:
    problems = []
    data = SHIPPED.read_bytes()
    for needle in (MARKER, SWITCH):
        if needle in data:
            problems.append(f"{SHIPPED.relative_to(ROOT)} contains {needle.decode()!r}: a test-only build was shipped")
    return problems


def check_recipes() -> list[str]:
    problems = []
    for rel in PRODUCTION_RECIPES:
        text = (ROOT / rel).read_text(encoding="utf-8")
        if SWITCH.decode() in text or "build_test_service" in text:
            problems.append(f"{rel} mentions the test-only plugin-service; a production recipe must not")
    # The payload directory ships to hubs: no test build lives there.
    for path in (ROOT / "payload").rglob("*"):
        if path.is_file() and "test" in path.name.lower() and "plugin-service" in path.name:
            problems.append(f"{path.relative_to(ROOT)}: a test build under payload/")
    return problems


def check_detector(test_service: Path | None) -> tuple[list[str], str]:
    """A build with the switch carries the marker (so its absence from the shipped one is meaningful)."""
    if test_service is None:
        import os
        zig = os.environ.get("OFFICIAL_ZIG") or shutil.which("zig")
        compiler = shutil.which("cc") or shutil.which("gcc")
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / "service"
            if sys.platform.startswith("linux") and compiler:
                sources = [ROOT / "payload/source/plugins" / n for n in
                           ("ingress.c", "supervisor.c", "package.c", "wire.c", "store.c", "proto.c", "vault.c", "broker.c")]
                cmd = [compiler, "-std=gnu99", "-O1", "-DPLUGIN_TEST_NO_CHROOT=1", "-DSEMANTIC_JSON_MAX_NODES=2048",
                       "-DSEMANTIC_JSON_MAX_DEPTH=16", "-w", "-ffunction-sections", "-fdata-sections", "-Wl,--gc-sections",
                       "-I", str(ROOT / "payload/source"),
                       "-I", str(ROOT / "payload/source/webui"), "-o", str(out), *map(str, sources),
                       str(ROOT / "payload/source/webui/semjson.c")]
                how = "built with the host compiler"
            elif zig:
                cmd = ["sh", str(ROOT / "tools/plugins/build_test_service.sh"), str(out)]
                how = "built by tools/plugins/build_test_service.sh"
            else:
                return [], "skipped: no Linux C compiler, no zig and no --test-service given"
            run = subprocess.run(cmd, capture_output=True, text=True, env={**os.environ, "OFFICIAL_ZIG": zig or ""})
            if run.returncode != 0:
                return [f"the test-only build failed to compile: {run.stderr[-400:]}"], ""
            data = out.read_bytes()
    else:
        data = test_service.read_bytes()
        how = f"read from {test_service}"
    if MARKER not in data:
        return [f"a build WITH the switch has no marker ({how}): the check proves nothing"], ""
    return [], f"a build with the switch carries the marker ({how})"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--test-service", type=Path, help="a plugin-service built with -DPLUGIN_TEST_NO_CHROOT")
    args = parser.parse_args()
    problems = check_shipped() + check_recipes()
    more, note = check_detector(args.test_service)
    problems += more
    for problem in problems:
        print(f"FAIL: {problem}", file=sys.stderr)
    if problems:
        return 1
    size = SHIPPED.stat().st_size
    print(f"ok: shipped plugin-service ({size} bytes) has no PLUGIN_TEST_NO_CHROOT marker or macro name")
    print("ok: no production recipe mentions the test-only build")
    print(f"ok: {note}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
