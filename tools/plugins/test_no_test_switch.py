#!/usr/bin/env python3
"""Prove the shipped plugin-service was built without the test-only switches.

PLUGIN_TEST_NO_CHROOT (payload/source/plugins/supervisor.c) makes the supervisor
start workers without the chroot, the privilege drop and the resource limits.
PLUGIN_FETCH_TEST_ROOTS (payload/source/plugins/fetch.c) swaps the embedded
root certificates for a test CA and enables the MELODIOUS_FETCH_TEST_* clock
and timeout overrides. Both exist only for offline tests and a production
binary must never contain them. A build with a switch carries its marker
string below; a build without it cannot. This checks:

  1. the shipped payload/bin/plugin-service does not contain either marker,
     macro name, or test-only environment variable name,
  2. no shipped recipe (repin.sh, the CI rebuild script, the installers, the
     release tooling) defines either macro or names the test build, and
  3. the detector works: a build WITH the switches (made by the test-only
     recipe) does contain both markers, so missing markers mean something.

Check 3 needs zig and BearSSL 0.6 (or --test-service) and is skipped, loudly,
without them.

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
FETCH_MARKER = b"MELODIOUS_TEST_ONLY=PLUGIN_FETCH_TEST_ROOTS"
FETCH_SWITCH = b"PLUGIN_FETCH_TEST_ROOTS"
FETCH_TEST_ENVS = (
    b"MELODIOUS_FETCH_TEST_NOW",
    b"MELODIOUS_FETCH_TEST_TOTAL_MS",
    b"MELODIOUS_FETCH_TEST_CONNECT_MS",
)
SHIPPED = ROOT / "payload/bin/plugin-service"
#: Files that build or ship a production artifact. The switches may appear only
#: in the test-only recipe, the sources that define them, and this check.
PRODUCTION_RECIPES = [
    "tools/repin.sh", "tools/absorb_main.sh", "build/build_harmony_tools_kali.sh", "tools/ci/rebuild_check.sh",
    "install_webui.py", "install_webui.ps1", "tools/releases/release.py", "tools/plugins/build_webos_plugin.sh",
    "desktop/src/hub-update.js", "desktop/src/hub-update/hub_update.sh",
]


def check_shipped() -> list[str]:
    problems = []
    data = SHIPPED.read_bytes()
    for needle in (MARKER, SWITCH, FETCH_MARKER, FETCH_SWITCH, *FETCH_TEST_ENVS):
        if needle in data:
            problems.append(f"{SHIPPED.relative_to(ROOT)} contains {needle.decode()!r}: a test-only build was shipped")
    return problems


def check_recipes() -> list[str]:
    problems = []
    for rel in PRODUCTION_RECIPES:
        text = (ROOT / rel).read_text(encoding="utf-8")
        if SWITCH.decode() in text or FETCH_SWITCH.decode() in text or "build_test_service" in text:
            problems.append(f"{rel} mentions the test-only plugin-service; a production recipe must not")
    # The payload directory ships to hubs: no test build lives there.
    for path in (ROOT / "payload").rglob("*"):
        if path.is_file() and "test" in path.name.lower() and "plugin-service" in path.name:
            problems.append(f"{path.relative_to(ROOT)}: a test build under payload/")
    return problems


def _bearssl_available() -> bool:
    import os
    env_dir = os.environ.get("BEARSSL")
    if env_dir and (Path(env_dir) / "inc/bearssl.h").is_file():
        return True
    for p in (
        ROOT / "build/tmp/bearssl-0.6/inc/bearssl.h",
        ROOT / "build/tmp/bearssl-0.6.tar.gz",
        Path.home() / ".cache/melodious-toolchains/bearssl-0.6.tar.gz",
        Path.home() / "Repos/harmony/harmony-hub-control/build/tmp/bearssl-0.6.tar.gz",
    ):
        if p.is_file():
            return True
    return False


def check_detector(test_service: Path | None) -> tuple[list[str], str]:
    """A build with the switches carries their markers (so absence from the shipped one is meaningful)."""
    expect = [MARKER]
    if test_service is None:
        import os
        zig = os.environ.get("OFFICIAL_ZIG") or shutil.which("zig")
        if not zig or not _bearssl_available():
            return [], "skipped: zig or BearSSL 0.6 unavailable and no --test-service given"
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / "service"
            roots = Path(tmp) / "test_roots.h"
            roots.write_text(
                "static const unsigned char _t_dn[] = { 0x30, 0x00 };\n"
                "static const unsigned char _t_n[] = { 0x01 };\n"
                "static const unsigned char _t_e[] = { 0x01 };\n"
                "static const br_x509_trust_anchor fetch_trust_anchors[] = {\n"
                "  { { (unsigned char *)_t_dn, sizeof _t_dn }, BR_X509_TA_CA,\n"
                "    { BR_KEYTYPE_RSA, { .rsa = { (unsigned char *)_t_n, sizeof _t_n, (unsigned char *)_t_e, sizeof _t_e } } } }\n"
                "};\n"
                "#define FETCH_TRUST_ANCHORS 1\n",
                encoding="utf-8",
            )
            cmd = ["sh", str(ROOT / "tools/plugins/build_test_service.sh"), str(out), str(roots)]
            how = "built by tools/plugins/build_test_service.sh with test roots"
            run = subprocess.run(cmd, capture_output=True, text=True, env={**os.environ, "OFFICIAL_ZIG": zig})
            if run.returncode != 0:
                return [f"the test-only build failed to compile: {run.stderr[-400:]}"], ""
            data = out.read_bytes()
            expect.append(FETCH_MARKER)
    else:
        data = test_service.read_bytes()
        how = f"read from {test_service}"
    missing = [m.decode() for m in expect if m not in data]
    if missing:
        return [f"a build WITH the switches has no marker(s) {missing} ({how}): the check proves nothing"], ""
    return [], f"a build with the switches carries {', '.join(m.decode() for m in expect)} ({how})"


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
    print(f"ok: shipped plugin-service ({size} bytes) has no test-only markers, macro names or env overrides")
    print("ok: no production recipe mentions the test-only build")
    print(f"ok: {note}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
