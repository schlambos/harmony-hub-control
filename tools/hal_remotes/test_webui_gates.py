#!/usr/bin/env python3
"""Builds and runs test_webui_gates.c (codex_webui reads the hal gates, #705)
and test_webui_hal_copy.c (its /api/version halCopy)."""
from __future__ import annotations

import json
import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
CC = os.environ.get("CC") or shutil.which("cc")


@unittest.skipUnless(CC and os.name == "posix", "needs a C compiler")
class WebuiReadsTheGates(unittest.TestCase):
    def test_multi_remote_detection(self):
        with tempfile.TemporaryDirectory(prefix="webui-gates-") as tmp:
            exe = Path(tmp) / "test"
            build = subprocess.run(
                [CC, "-std=gnu99", "-O1", "-w", "-I", "payload/source", "-I", "payload/source/webui",
                 f'-DTEST_DIR="{tmp}"', "-o", str(exe), "tools/hal_remotes/test_webui_gates.c"],
                cwd=ROOT, capture_output=True, text=True,
            )
            self.assertEqual(build.returncode, 0, build.stderr)
            run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)

    def test_hal_copy_state(self):
        patch = json.loads((ROOT / "payload/helpers/hal_remotes_patch.json").read_text(encoding="utf-8"))
        sources = (ROOT / "payload/source/webui/SOURCES").read_text(encoding="utf-8").split()
        others = [s for s in sources if not s.endswith(("/main.c", "/sysconfig.c"))]
        with tempfile.TemporaryDirectory(prefix="webui-hal-copy-") as tmp:
            exe = Path(tmp) / "test"
            build = subprocess.run(
                [CC, "-std=gnu99", "-O1", "-w", "-I", "payload/source", "-I", "payload/source/webui",
                 f'-DTEST_DIR="{tmp}"', f'-DPATCHED_MD5="{patch["patched_md5"]}"', "-o", str(exe),
                 "tools/hal_remotes/test_webui_hal_copy.c", *others],
                cwd=ROOT, capture_output=True, text=True,
            )
            self.assertEqual(build.returncode, 0, build.stderr)
            run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)


if __name__ == "__main__":
    unittest.main(verbosity=2)
